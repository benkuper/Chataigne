#!/usr/bin/env bash
set -euo pipefail

target_arch=${1:?target architecture required}
cache_dir=${2:?APT cache directory required}
case "$target_arch" in
    armhf|arm64) ;;
    *) echo "Unsupported Raspberry Pi architecture: $target_arch" >&2; exit 1 ;;
esac

# Advancing the Jammy snapshot changes the cache key for both architectures.
snapshot=20261208T160000Z
sources=$(mktemp --suffix=.list)
trap 'rm -f "$sources"' EXIT
chmod 644 "$sources"
mkdir -p "$cache_dir/lists" "$cache_dir/archives"
sudo dpkg --add-architecture "$target_arch"

apt_options=(
    -o "Dir::Etc::sourcelist=$sources"
    -o Dir::Etc::sourceparts=-
    -o "Dir::State::lists=$cache_dir/lists"
    -o "Dir::Cache::archives=$cache_dir/archives"
    -o Acquire::Languages=none
    -o Acquire::IndexTargets::deb::CNF::DefaultEnabled=false
    -o Acquire::IndexTargets::deb::DEP-11::DefaultEnabled=false
    -o Acquire::Retries=2
    -o Acquire::https::Timeout=15
    -o APT::Keep-Downloaded-Packages=true
)
packages=("crossbuild-essential-$target_arch" ladspa-sdk cmake)
for package in libasound2-dev libjack-jackd2-dev libfreetype6-dev libx11-dev \
    libxcomposite-dev libxcursor-dev libxinerama-dev libxext-dev libxrandr-dev \
    libxrender-dev libwebkit2gtk-4.0-dev libglu1-mesa-dev mesa-common-dev \
    libcurl4-openssl-dev libssl-dev libmosquitto-dev libmosquittopp-dev \
    libbluetooth-dev libusb-1.0-0-dev libhidapi-dev libsdl2-dev libmpv-dev \
    libgpiod-dev libavahi-client-dev; do
    packages+=("$package:$target_arch")
done

write_sources() {
    local mode=$1 suite native_mirror
    local keyring=/usr/share/keyrings/ubuntu-archive-keyring.gpg
    for suite in jammy jammy-updates jammy-security; do
        if [[ "$mode" == snapshot ]]; then
            printf 'deb [arch=amd64,%s signed-by=%s] https://snapshot.ubuntu.com/ubuntu/%s %s main universe\n' \
                "$target_arch" "$keyring" "$snapshot" "$suite"
        else
            native_mirror=archive.ubuntu.com
            # Use the security origin rather than a potentially lagging copy
            # on the regular archive mirror.
            if [[ "$suite" == jammy-security ]]; then native_mirror=security.ubuntu.com; fi
            printf 'deb [arch=amd64 signed-by=%s] https://%s/ubuntu %s main universe\n' "$keyring" "$native_mirror" "$suite"
            printf 'deb [arch=%s signed-by=%s] https://ports.ubuntu.com/ubuntu-ports %s main universe\n' "$target_arch" "$keyring" "$suite"
        fi
    done > "$sources"
}

newest_common_version() {
    local available candidate best='' package
    available=$(apt-cache "${apt_options[@]}" madison "$1" | awk '{print $3}' | LC_ALL=C sort -u)
    for package in "${@:2}"; do
        available=$(LC_ALL=C comm -12 <(printf '%s\n' "$available") \
            <(apt-cache "${apt_options[@]}" madison "$package" | awk '{print $3}' | LC_ALL=C sort -u))
    done
    for candidate in $available; do
        if [[ -z "$best" ]] || dpkg --compare-versions "$candidate" gt "$best"; then
            best=$candidate
        fi
    done
    if [[ -z "$best" ]]; then
        apt-cache "${apt_options[@]}" policy "$@" >&2
        echo "::error::No shared Ubuntu package version for $*" >&2
        return 1
    fi
    printf '%s\n' "$best"
}

resolve_build_packages() {
    local dbus_version headers_version package
    local dbus_packages=(dbus:amd64 libdbus-1-3:amd64 "libdbus-1-3:$target_arch" "libdbus-1-dev:$target_arch")
    local headers_packages=(linux-libc-dev:amd64 "linux-libc-dev:$target_arch")
    # Live mirrors can expose security updates for one architecture first.
    # Resolve the shared versions before asking APT to co-install each pair.
    dbus_version=$(newest_common_version "${dbus_packages[@]}") || return
    headers_version=$(newest_common_version "${headers_packages[@]}") || return
    planned_packages=("${packages[@]}")
    for package in "${dbus_packages[@]}"; do planned_packages+=("$package=$dbus_version"); done
    for package in "${headers_packages[@]}"; do planned_packages+=("$package=$headers_version"); done
    echo "Matched amd64/$target_arch DBus $dbus_version and Linux headers $headers_version."
}

prepare_downloads() {
    local mode=$1
    write_sources "$mode"
    # No package is installed until APT resolves and downloads the entire set.
    # On live mirrors APT still enforces exact matching for Multi-Arch: same.
    # Run the timeout as root so it also stops APT itself and releases its
    # locks. Timing out sudo from the outside can leave its child running.
    if ! sudo timeout --kill-after=10s 3m apt-get "${apt_options[@]}" --error-on=any update; then
        # A mirror may briefly serve indexes from different sync points.
        # Retry the signed index transaction once, only on the live fallback.
        [[ "$mode" == live ]] || return 1
        sudo timeout --kill-after=10s 2m apt-get "${apt_options[@]}" --error-on=any update || return
    fi
    resolve_build_packages || return
    sudo timeout --kill-after=10s 12m apt-get "${apt_options[@]}" -y --allow-downgrades --download-only install "${planned_packages[@]}" || return
    printf '%s\n' "$mode" > "$cache_dir/source"
}

cached_source=''
if [[ -f "$cache_dir/source" ]]; then
    read -r cached_source < "$cache_dir/source"
fi

apt_cache_ready=false
if [[ "$cached_source" == snapshot || "$cached_source" == live ]]; then
    write_sources "$cached_source"
    # The runner image can change or a cache can be incomplete. Test the plan
    # locally before deciding to skip both the package index and archive fetches.
    if resolve_build_packages \
        && apt_plan=$(sudo apt-get "${apt_options[@]}" -y --allow-downgrades --download-only --print-uris install "${planned_packages[@]}") \
        && ! grep -q "^'" <<< "$apt_plan"; then
        echo "Reusing cached $target_arch APT indexes and packages ($cached_source)."
        apt_cache_ready=true
    else
        echo "::warning::Cached $target_arch packages do not satisfy this runner. Refreshing APT files."
    fi
fi

if [[ "$apt_cache_ready" == false ]]; then
    if ! prepare_downloads snapshot; then
        echo "::warning::Pinned Ubuntu snapshot unavailable. Resolving a complete set from the signed Ubuntu archive and ports mirrors."
        prepare_downloads live
    fi
fi

sudo apt-get "${apt_options[@]}" -y --allow-downgrades --no-download install "${planned_packages[@]}"

# The Actions cache runs unprivileged. Save complete indexes and packages
# without APT's locks or interrupted downloads.
sudo find "$cache_dir/lists" "$cache_dir/archives" -maxdepth 1 \( -name lock -o -name partial -o -name auxfiles \) -exec rm -rf -- {} +
sudo chown -R "$(id -u):$(id -g)" "$cache_dir"
