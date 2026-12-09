#!/usr/bin/env bash
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive

apt_options=(-o Acquire::Retries=3 -o Acquire::http::Timeout=30 -o Acquire::https::Timeout=30)

select_package() {
    local package candidate
    for package in "$@"; do
        candidate=$(LC_ALL=C apt-cache policy "$package" | awk '/Candidate:/ { print $2 }')
        if [[ -n "$candidate" && "$candidate" != '(none)' ]]; then
            printf '%s\n' "$package"
            return 0
        fi
    done
    echo "::error::None of the package alternatives are available: $*" >&2
    return 1
}

install_smoke_dependencies() {
    local curl pulse jack pipewire gcrypt
    apt-get "${apt_options[@]}" --error-on=any update >/dev/null || return 1
    # Resolve and install together, using the packages native to each distro.
    curl=$(select_package libcurl4 libcurl4t64) || return 1
    pulse=$(select_package libpulse0 libpulse0t64) || return 1
    jack=$(select_package libjack-jackd2-0 libjack0) || return 1
    pipewire=$(select_package libpipewire-0.3-0 libpipewire-0.3-0t64) || return 1
    gcrypt=$(select_package libgcrypt20 libgcrypt20t64) || return 1
    apt-get "${apt_options[@]}" install -y --no-install-recommends \
        xvfb xauth file "$curl" "$pulse" "$jack" "$pipewire" "$gcrypt" libsystemd0 >/dev/null
}

if install_smoke_dependencies; then
    exit 0
fi

# Retry with fresh indexes. A 404 for a package listed in a stale mirror index
# is not retried by Acquire::Retries alone.
. /etc/os-release
if [[ "$ID" == ubuntu ]]; then
    echo "::warning::AppImage smoke-test dependencies failed on the default Ubuntu archive. Trying the independent mirror."
    bash "$(dirname "$0")/configure-ubuntu-mirror.sh" http
else
    echo "::warning::Retrying AppImage smoke-test dependencies after refreshing APT indexes."
fi
install_smoke_dependencies
