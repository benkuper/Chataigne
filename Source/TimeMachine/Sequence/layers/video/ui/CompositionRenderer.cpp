/*
  ==============================================================================

	CompositionRenderer.cpp
	GL compositor for the video signal. See CompositionRenderer.h.

	The message thread publishes active cues. The holder GL thread renders them
	into layers and composites those layers for the display surfaces.

  ==============================================================================
*/

#include "TimeMachine/TimeMachineIncludes.h"
#include "CompositionRenderer.h"
#include "../ChataigneVideoLayer.h"
#include "../MPVPlayer.h"

#include <map>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <memory>
#include <tuple>
#include <utility>

using namespace juce;
using namespace juce::gl;

#if JUCE_WINDOWS
namespace
{
	// JUCE's Windows software window uses opaque, four-byte RGB pixels on
	// 32-bit desktops. Expose the composed BGRA frame as that same format
	// without copying or blending its unused alpha byte.
	class OpaqueDisplayImage final : public ImagePixelData
	{
	public:
		explicit OpaqueDisplayImage(Image source)
			: ImagePixelData(Image::RGB, source.getWidth(), source.getHeight()), frame(std::move(source)) {}

		std::unique_ptr<LowLevelGraphicsContext> createLowLevelContext() override
		{
			return std::make_unique<LowLevelGraphicsSoftwareRenderer>(Image(*this));
		}

		Ptr clone() override { return new OpaqueDisplayImage(frame.createCopy()); }
		std::unique_ptr<ImageType> createType() const override { return std::make_unique<SoftwareImageType>(); }

		void initialiseBitmapData(Image::BitmapData& bitmap, int x, int y, Image::BitmapData::ReadWriteMode mode) override
		{
			Image::BitmapData pixels(frame, x, y, bitmap.width, bitmap.height, mode);
			bitmap.data = pixels.data;
			bitmap.size = pixels.size;
			bitmap.lineStride = pixels.lineStride;
			bitmap.pixelStride = pixels.pixelStride;
			bitmap.pixelFormat = Image::RGB;
			bitmap.dataReleaser = std::move(pixels.dataReleaser);
		}
	private:
		Image frame;
	};
}
#endif

// ==============================================================================
// GL program (one shared program, all contexts share GL objects)
// ==============================================================================

namespace
{
	const char* blitVertexShader =
		"#version 120\n"
		"varying vec2 vUv;\n"
		"\n"
		"void main()\n"
		"{\n"
		"	gl_Position = vec4(gl_Vertex.xy, 0.0, 1.0);\n"
		"	vUv = gl_MultiTexCoord0.xy;\n"
		"}\n";

	const char* blitFragmentShader =
		"#version 120\n"
		"varying vec2 vUv;\n"
		"\n"
		"uniform sampler2D uSrc;\n"
		"uniform sampler2D uDst;\n"
		"uniform vec4 uRect;\n"
		"uniform float uOpacity;\n"
		"uniform int uMode;\n"
		"uniform int uFlipY;\n"
		"uniform int uFeatherOn;\n"
		"uniform vec4 uFeather;\n"
		"uniform float uFeatherAmount;\n"
		"\n"
		"vec3 blendF(vec3 s, vec3 d, int m)\n"
		"{\n"
		"	if (m == 1) return min(s + d, vec3(1.0));\n"
		"	if (m == 2) return s * d;\n"
		"	if (m == 3) return s + d - s * d;\n"
		"	if (m == 4) return max(s, d);\n"
		"	if (m == 5) return min(s, d);\n"
		"	if (m == 7) return abs(s - d);\n"
		"	if (m == 8) return s + d - 2.0 * s * d;\n"
		"	if (m == 6) return mix(2.0 * d * s, 1.0 - 2.0 * (1.0 - d) * (1.0 - s), step(vec3(0.5), s));\n"
		"	return s;\n"
		"}\n"
		"\n"
		"void main()\n"
		"{\n"
		"	vec4 dst = texture2D(uDst, vec2(vUv.x, 1.0 - vUv.y));\n"
		"\n"
		"	vec2 inside = (vUv - uRect.xy) / max(uRect.zw - uRect.xy, vec2(0.0001));\n"
		"	if (inside.x < 0.0 || inside.x > 1.0 || inside.y < 0.0 || inside.y > 1.0)\n"
		"	{\n"
		"		gl_FragColor = dst;\n"
		"		return;\n"
		"	}\n"
		"\n"
		"	vec2 srcUV = (uFlipY == 1) ? vec2(inside.x, 1.0 - inside.y) : inside;\n"
		"	vec4 src = texture2D(uSrc, srcUV);\n"
		"	float sa = src.a * uOpacity;\n"
		"	if (sa <= 0.001)\n"
		"	{\n"
		"		gl_FragColor = dst;\n"
		"		return;\n"
		"	}\n"
		"\n"
		"	float da = max(dst.a, 0.0001);\n"
		"	vec3 sCol = src.rgb / max(src.a, 0.0001);\n"
		"	vec3 dCol = dst.rgb / da;\n"
		"	vec3 bCol = blendF(sCol, dCol, uMode);\n"
		"\n"
		"	float ao = sa + dst.a * (1.0 - sa);\n"
		"	vec3 outCol = sa * bCol + (1.0 - sa) * dst.rgb;\n"
		"\n"
		"	if (uFeatherOn == 1)\n"
		"	{\n"
		"		float fade = 1.0;\n"
		"		if (uFeather.x > 0.0 && vUv.x < uFeather.x) fade = min(fade, vUv.x / uFeather.x);\n"
		"		if (uFeather.y > 0.0 && vUv.x >= 1.0 - uFeather.y) fade = min(fade, (1.0 - vUv.x) / uFeather.y);\n"
		"		if (uFeather.z > 0.0 && vUv.y < uFeather.z) fade = min(fade, vUv.y / uFeather.z);\n"
		"		if (uFeather.w > 0.0 && vUv.y >= 1.0 - uFeather.w) fade = min(fade, (1.0 - vUv.y) / uFeather.w);\n"
		"		fade = 1.0 - uFeatherAmount * (1.0 - fade);\n"
		"		outCol *= fade;\n"
		"	}\n"
		"\n"
		"	gl_FragColor = vec4(outCol, ao);\n"
		"}\n";

	const char* warpFragmentShader =
		"#version 120\n"
		"varying vec2 vUv;\n"
		"uniform sampler2D uTex;\n"
		"uniform int uFlipY;\n"
		"\n"
		"void main()\n"
		"{\n"
		"	vec2 uv = (uFlipY == 1) ? vec2(vUv.x, 1.0 - vUv.y) : vUv;\n"
		"	gl_FragColor = texture2D(uTex, uv);\n"
		"}\n";

	// Fullscreen corner pin: dest pixel → source UV via inverse homography.
	// Avoids the diagonal crease you get from triangulating one deformed GL quad.
	const char* homographyFragmentShader =
		"#version 120\n"
		"varying vec2 vUv;\n"
		"uniform sampler2D uTex;\n"
		"uniform int uFlipY;\n"
		"uniform mat3 uHinv;\n"
		"\n"
		"void main()\n"
		"{\n"
		"	vec3 h = uHinv * vec3(vUv, 1.0);\n"
		"	if (abs(h.z) < 1.0e-6) { gl_FragColor = vec4(0.0, 0.0, 0.0, 1.0); return; }\n"
		"	vec2 uv = h.xy / h.z;\n"
		"	if (uv.x < -0.001 || uv.x > 1.001 || uv.y < -0.001 || uv.y > 1.001)\n"
		"	{\n"
		"		gl_FragColor = vec4(0.0, 0.0, 0.0, 1.0);\n"
		"		return;\n"
		"	}\n"
		"	uv = clamp(uv, 0.0, 1.0);\n"
		"	if (uFlipY == 1) uv.y = 1.0 - uv.y;\n"
		"	gl_FragColor = texture2D(uTex, uv);\n"
		"}\n";

	static bool compileLinkProgram(const char* vsSrc, const char* fsSrc, GLuint& programOut, const char* label)
	{
		GLuint v = glCreateShader(GL_VERTEX_SHADER);
		glShaderSource(v, 1, &vsSrc, nullptr);
		glCompileShader(v);

		GLuint f = glCreateShader(GL_FRAGMENT_SHADER);
		glShaderSource(f, 1, &fsSrc, nullptr);
		glCompileShader(f);

		GLint ok = 0;
		char log[1024] = { 0 };

		glGetShaderiv(v, GL_COMPILE_STATUS, &ok);
		if (ok == 0)
		{
			glGetShaderInfoLog(v, sizeof(log), nullptr, log);
			NLOGERROR("Video", String(label) + " vertex shader error : " << String(log));
			glDeleteShader(v); glDeleteShader(f);
			return false;
		}

		glGetShaderiv(f, GL_COMPILE_STATUS, &ok);
		if (ok == 0)
		{
			glGetShaderInfoLog(f, sizeof(log), nullptr, log);
			NLOGERROR("Video", String(label) + " fragment shader error : " << String(log));
			glDeleteShader(v); glDeleteShader(f);
			return false;
		}

		GLuint program = glCreateProgram();
		glAttachShader(program, v);
		glAttachShader(program, f);
		glLinkProgram(program);

		glGetProgramiv(program, GL_LINK_STATUS, &ok);
		if (ok == 0)
		{
			glGetProgramInfoLog(program, sizeof(log), nullptr, log);
			NLOGERROR("Video", String(label) + " program link error : " << String(log));
			glDeleteProgram(program);
			glDeleteShader(v); glDeleteShader(f);
			return false;
		}

		glDeleteShader(v);
		glDeleteShader(f);
		programOut = program;
		return true;
	}

	struct CompositorGL
	{
		GLuint program = 0;
		bool failed = false;

		GLint uSrc = -1;
		GLint uDst = -1;
		GLint uRect = -1;
		GLint uOpacity = -1;
		GLint uMode = -1;
		GLint uFlipY = -1;
		GLint uFeatherOn = -1;
		GLint uFeather = -1;
		GLint uFeatherAmount = -1;

		void ensure()
		{
			if (program != 0 || failed) return;
			if (!compileLinkProgram(blitVertexShader, blitFragmentShader, program, "Compositor"))
			{
				failed = true;
				return;
			}

			uSrc = glGetUniformLocation(program, "uSrc");
			uDst = glGetUniformLocation(program, "uDst");
			uRect = glGetUniformLocation(program, "uRect");
			uOpacity = glGetUniformLocation(program, "uOpacity");
			uMode = glGetUniformLocation(program, "uMode");
			uFlipY = glGetUniformLocation(program, "uFlipY");
			uFeatherOn = glGetUniformLocation(program, "uFeatherOn");
			uFeather = glGetUniformLocation(program, "uFeather");
			uFeatherAmount = glGetUniformLocation(program, "uFeatherAmount");
		}
	};

	struct WarpGL
	{
		GLuint program = 0;
		bool failed = false;
		GLint uTex = -1;
		GLint uFlipY = -1;

		void ensure()
		{
			if (program != 0 || failed) return;
			if (!compileLinkProgram(blitVertexShader, warpFragmentShader, program, "Warp blit"))
			{
				failed = true;
				return;
			}
			uTex = glGetUniformLocation(program, "uTex");
			uFlipY = glGetUniformLocation(program, "uFlipY");
		}
	};

	struct HomographyGL
	{
		GLuint program = 0;
		bool failed = false;
		GLint uTex = -1;
		GLint uFlipY = -1;
		GLint uHinv = -1;

		void ensure()
		{
			if (program != 0 || failed) return;
			if (!compileLinkProgram(blitVertexShader, homographyFragmentShader, program, "Homography warp"))
			{
				failed = true;
				return;
			}
			uTex = glGetUniformLocation(program, "uTex");
			uFlipY = glGetUniformLocation(program, "uFlipY");
			uHinv = glGetUniformLocation(program, "uHinv");
		}
	};

	CompositorGL compositorGL;
	WarpGL warpGL;
	HomographyGL homographyGL;

	inline void normToNdc(float x, float y, float& ndcX, float& ndcY)
	{
		ndcX = x * 2.0f - 1.0f;
		ndcY = 1.0f - y * 2.0f;
	}

	bool invert3x3(const float m[9], float out[9])
	{
		const float a = m[0], b = m[1], c = m[2];
		const float d = m[3], e = m[4], f = m[5];
		const float g = m[6], h = m[7], i = m[8];
		const float A = e * i - f * h;
		const float B = f * g - d * i;
		const float C = d * h - e * g;
		const float det = a * A + b * B + c * C;
		if (std::fabs(det) < 1.0e-8f) return false;
		const float inv = 1.0f / det;
		out[0] = A * inv;
		out[1] = (c * h - b * i) * inv;
		out[2] = (b * f - c * e) * inv;
		out[3] = B * inv;
		out[4] = (a * i - c * g) * inv;
		out[5] = (c * d - a * f) * inv;
		out[6] = C * inv;
		out[7] = (b * g - a * h) * inv;
		out[8] = (a * e - b * d) * inv;
		return true;
	}

	// Homography mapping unit-square corners → destination quad (TL,TR,BR,BL).
	// Solves the standard 8-parameter system with h22 = 1.
	bool homographyFromUnitSquare(const float dst[4][2], float H[9])
	{
		const float src[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
		double A[8][8] = {};
		double b[8] = {};

		for (int k = 0; k < 4; ++k)
		{
			const double x = src[k][0], y = src[k][1];
			const double X = dst[k][0], Y = dst[k][1];
			const int r0 = k * 2, r1 = k * 2 + 1;
			A[r0][0] = x; A[r0][1] = y; A[r0][2] = 1.0;
			A[r0][6] = -X * x; A[r0][7] = -X * y;
			b[r0] = X;
			A[r1][3] = x; A[r1][4] = y; A[r1][5] = 1.0;
			A[r1][6] = -Y * x; A[r1][7] = -Y * y;
			b[r1] = Y;
		}

		// Gaussian elimination with partial pivoting.
		for (int col = 0; col < 8; ++col)
		{
			int pivot = col;
			for (int r = col + 1; r < 8; ++r)
				if (std::fabs(A[r][col]) > std::fabs(A[pivot][col])) pivot = r;
			if (std::fabs(A[pivot][col]) < 1.0e-10) return false;
			if (pivot != col)
			{
				for (int c = 0; c < 8; ++c) std::swap(A[pivot][c], A[col][c]);
				std::swap(b[pivot], b[col]);
			}
			const double div = A[col][col];
			for (int c = col; c < 8; ++c) A[col][c] /= div;
			b[col] /= div;
			for (int r = 0; r < 8; ++r)
			{
				if (r == col) continue;
				const double f = A[r][col];
				for (int c = col; c < 8; ++c) A[r][c] -= f * A[col][c];
				b[r] -= f * b[col];
			}
		}

		for (int i = 0; i < 8; ++i) H[i] = (float) b[i];
		H[8] = 1.0f;
		return true;
	}

	void drawHomographyCornerWarp(const CompositionRenderer::SceneSettings& settings)
	{
		homographyGL.ensure();
		if (homographyGL.program == 0) return;

		const float dst[4][2] = {
			{ settings.cornerTL[0], settings.cornerTL[1] },
			{ settings.cornerTR[0], settings.cornerTR[1] },
			{ settings.cornerBR[0], settings.cornerBR[1] },
			{ settings.cornerBL[0], settings.cornerBL[1] }
		};

		float H[9], Hinv[9];
		if (!homographyFromUnitSquare(dst, H) || !invert3x3(H, Hinv))
			return;

		glUseProgram(homographyGL.program);
		glUniform1i(homographyGL.uTex, 0);
		glUniform1i(homographyGL.uFlipY, 1);
		// GLSL mat3 is column-major; Hinv is row-major → transpose on upload.
		glUniformMatrix3fv(homographyGL.uHinv, 1, GL_TRUE, Hinv);

		glDisable(GL_DEPTH_TEST);
		glDisable(GL_SCISSOR_TEST);
		glDisable(GL_BLEND);
		glDisable(GL_CULL_FACE);

		glBegin(GL_QUADS);
		glMultiTexCoord2f(GL_TEXTURE0, 0.0f, 0.0f); glVertex2f(-1.0f, 1.0f);
		glMultiTexCoord2f(GL_TEXTURE0, 1.0f, 0.0f); glVertex2f( 1.0f, 1.0f);
		glMultiTexCoord2f(GL_TEXTURE0, 1.0f, 1.0f); glVertex2f( 1.0f,-1.0f);
		glMultiTexCoord2f(GL_TEXTURE0, 0.0f, 1.0f); glVertex2f(-1.0f,-1.0f);
		glEnd();
		glUseProgram(0);
	}

	float catmullRom1D(float p0, float p1, float p2, float p3, float t)
	{
		const float t2 = t * t;
		const float t3 = t2 * t;
		return 0.5f * ((2.0f * p1)
			+ (-p0 + p2) * t
			+ (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2
			+ (-p0 + 3.0f * p1 - 3.0f * p2 + p3) * t3);
	}

	void sampleMeshPoint(const CompositionRenderer::SceneSettings& settings,
		int cols, int rows, int cx, int cy, float& ox, float& oy)
	{
		const int xIn = jlimit(0, cols, cx);
		const int yIn = jlimit(0, rows, cy);
		const int idx = (yIn * (cols + 1) + xIn) * 2;
		ox = settings.meshPoints[idx];
		oy = settings.meshPoints[idx + 1];
	}

	void evaluateLinearMeshPoint(const CompositionRenderer::SceneSettings& settings,
		int cols, int rows, float u, float v, float& x, float& y)
	{
		const float gx = u * (float) cols;
		const float gy = v * (float) rows;
		const int i = jlimit(0, cols - 1, (int) std::floor(gx));
		const int j = jlimit(0, rows - 1, (int) std::floor(gy));
		const float tx = jlimit(0.0f, 1.0f, gx - (float) i);
		const float ty = jlimit(0.0f, 1.0f, gy - (float) j);

		float x00, y00, x10, y10, x01, y01, x11, y11;
		sampleMeshPoint(settings, cols, rows, i, j, x00, y00);
		sampleMeshPoint(settings, cols, rows, i + 1, j, x10, y10);
		sampleMeshPoint(settings, cols, rows, i, j + 1, x01, y01);
		sampleMeshPoint(settings, cols, rows, i + 1, j + 1, x11, y11);

		const float x0 = x00 + (x10 - x00) * tx;
		const float y0 = y00 + (y10 - y00) * tx;
		const float x1 = x01 + (x11 - x01) * tx;
		const float y1 = y01 + (y11 - y01) * tx;
		x = x0 + (x1 - x0) * ty;
		y = y0 + (y1 - y0) * ty;
	}

	void evaluateSmoothMeshPoint(const CompositionRenderer::SceneSettings& settings,
		int cols, int rows, float u, float v, float& x, float& y)
	{
		const float gx = u * (float) cols;
		const float gy = v * (float) rows;
		const int i = jlimit(0, cols - 1, (int) std::floor(gx));
		const int j = jlimit(0, rows - 1, (int) std::floor(gy));
		const float tx = jlimit(0.0f, 1.0f, gx - (float) i);
		const float ty = jlimit(0.0f, 1.0f, gy - (float) j);

		// Linear-extrapolated ghost points outside the grid. Clamping (repeating
		// the edge) makes Catmull-Rom bow an identity mesh as soon as Mesh Warp
		// is enabled; extrapolation keeps a regular grid perfectly flat.
		auto ctrl = [&](int cx, int cy, float& ox, float& oy)
		{
			const int xIn = jlimit(0, cols, cx);
			const int yIn = jlimit(0, rows, cy);
			sampleMeshPoint(settings, cols, rows, xIn, yIn, ox, oy);

			if (cx != xIn)
			{
				const int xOther = jlimit(0, cols, xIn + (cx < xIn ? 1 : -1));
				float bx, by;
				sampleMeshPoint(settings, cols, rows, xOther, yIn, bx, by);
				ox = 2.0f * ox - bx;
				oy = 2.0f * oy - by;
			}
			if (cy != yIn)
			{
				const int yOther = jlimit(0, rows, yIn + (cy < yIn ? 1 : -1));
				float nx, ny;
				sampleMeshPoint(settings, cols, rows, xIn, yOther, nx, ny);
				if (cx != xIn)
				{
					const int xOther = jlimit(0, cols, xIn + (cx < xIn ? 1 : -1));
					float bx, by;
					sampleMeshPoint(settings, cols, rows, xOther, yOther, bx, by);
					nx = 2.0f * nx - bx;
					ny = 2.0f * ny - by;
				}
				ox = 2.0f * ox - nx;
				oy = 2.0f * oy - ny;
			}
		};

		float px[4][4], py[4][4];
		for (int jj = 0; jj < 4; ++jj)
			for (int ii = 0; ii < 4; ++ii)
				ctrl(i + ii - 1, j + jj - 1, px[jj][ii], py[jj][ii]);

		float rx[4], ry[4];
		for (int jj = 0; jj < 4; ++jj)
		{
			rx[jj] = catmullRom1D(px[jj][0], px[jj][1], px[jj][2], px[jj][3], tx);
			ry[jj] = catmullRom1D(py[jj][0], py[jj][1], py[jj][2], py[jj][3], tx);
		}
		x = catmullRom1D(rx[0], rx[1], rx[2], rx[3], ty);
		y = catmullRom1D(ry[0], ry[1], ry[2], ry[3], ty);
	}

	void evaluateMeshPoint(const CompositionRenderer::SceneSettings& settings,
		int cols, int rows, float u, float v, float& x, float& y)
	{
		if (settings.meshWarpMode == CompositionRenderer::SceneSettings::MeshWarpMode::Linear)
			evaluateLinearMeshPoint(settings, cols, rows, u, v, x, y);
		else
			evaluateSmoothMeshPoint(settings, cols, rows, u, v, x, y);
	}

	void drawWarpedMesh(const CompositionRenderer::SceneSettings& settings)
	{
		const bool useMesh = settings.meshWarp && settings.meshPointsValid;
		if (!useMesh)
		{
			drawHomographyCornerWarp(settings);
			return;
		}

		warpGL.ensure();
		if (warpGL.program == 0) return;

		const int cols = jlimit(1, CompositionRenderer::SceneSettings::kMaxMeshDiv, settings.meshCols);
		const int rows = jlimit(1, CompositionRenderer::SceneSettings::kMaxMeshDiv, settings.meshRows);
		const bool linear = settings.meshWarpMode == CompositionRenderer::SceneSettings::MeshWarpMode::Linear;

		// Bezier (Catmull-Rom): dense tessellation for a smooth surface.
		// Linear: one quad per control cell (two triangles) — faceted mapping.
		const int kTessPerCell = linear ? 1 : 10;
		const int tessU = cols * kTessPerCell;
		const int tessV = rows * kTessPerCell;

		glUseProgram(warpGL.program);
		glUniform1i(warpGL.uTex, 0);
		glUniform1i(warpGL.uFlipY, 1); // composite FBO: image top at v=1

		glDisable(GL_DEPTH_TEST);
		glDisable(GL_SCISSOR_TEST);
		glDisable(GL_BLEND);
		glDisable(GL_CULL_FACE);

		glBegin(GL_TRIANGLES);
		for (int j = 0; j < tessV; ++j)
		{
			for (int i = 0; i < tessU; ++i)
			{
				const float u0 = (float) i / (float) tessU;
				const float u1 = (float) (i + 1) / (float) tessU;
				const float v0 = (float) j / (float) tessV;
				const float v1 = (float) (j + 1) / (float) tessV;

				float x00, y00, x10, y10, x11, y11, x01, y01;
				evaluateMeshPoint(settings, cols, rows, u0, v0, x00, y00);
				evaluateMeshPoint(settings, cols, rows, u1, v0, x10, y10);
				evaluateMeshPoint(settings, cols, rows, u1, v1, x11, y11);
				evaluateMeshPoint(settings, cols, rows, u0, v1, x01, y01);

				float nx, ny;
				auto emit = [&](float x, float y, float u, float v)
				{
					normToNdc(x, y, nx, ny);
					glMultiTexCoord2f(GL_TEXTURE0, u, v);
					glVertex2f(nx, ny);
				};

				emit(x00, y00, u0, v0); emit(x10, y10, u1, v0); emit(x11, y11, u1, v1);
				emit(x00, y00, u0, v0); emit(x11, y11, u1, v1); emit(x01, y01, u0, v1);
			}
		}
		glEnd();
		glUseProgram(0);
	}
}

// ==============================================================================
// Per-layer framebuffers (live on the holder GL thread)
// ==============================================================================

namespace
{
	struct FeatherVec { float x, y, z, w; };

	struct LayerFBO
	{
		OpenGLFrameBuffer fbo;
		uint64_t frameId = 0;
		const VideoLayerClip* thumbnailClip = nullptr;
		double lastThumbnailRequestTime = -1.0;
		String lastLoadedPath;
	};

	std::map<VideoPlayerEngine*, std::unique_ptr<LayerFBO>> layerFBOs;
	uint64_t nextLayerFrameId = 0; // holder GL thread only
	CriticalSection layerFBOLock;
	Array<CompositionRenderer::Cue> activeCues;
	CriticalSection activeCuesLock;

	void drawFullscreenQuad()
	{
		glDisable(GL_DEPTH_TEST);
		glDisable(GL_SCISSOR_TEST);
		glDisable(GL_BLEND);
		glDisable(GL_CULL_FACE);

		glBegin(GL_QUADS);
		glMultiTexCoord2f(GL_TEXTURE0, 0.0f, 0.0f); glVertex2f(-1.0f, 1.0f);
		glMultiTexCoord2f(GL_TEXTURE0, 1.0f, 0.0f); glVertex2f( 1.0f, 1.0f);
		glMultiTexCoord2f(GL_TEXTURE0, 1.0f, 1.0f); glVertex2f( 1.0f,-1.0f);
		glMultiTexCoord2f(GL_TEXTURE0, 0.0f, 1.0f); glVertex2f(-1.0f,-1.0f);
		glEnd();
	}

	void renderPass(GLuint srcTex, GLuint dstTex,
		float u0, float v0, float u1, float v1,
		float opacity, int mode, int flipY,
		int featherOn, float featherAmount, const FeatherVec& feather)
	{
		compositorGL.ensure();
		if (compositorGL.program == 0) return;

		glUseProgram(compositorGL.program);

		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, srcTex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glActiveTexture(GL_TEXTURE1);
		glBindTexture(GL_TEXTURE_2D, dstTex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		glUniform1i(compositorGL.uSrc, 0);
		glUniform1i(compositorGL.uDst, 1);
		glUniform4f(compositorGL.uRect, u0, v0, u1, v1);
		glUniform1f(compositorGL.uOpacity, opacity);
		glUniform1i(compositorGL.uMode, mode);
		glUniform1i(compositorGL.uFlipY, flipY);
		glUniform1i(compositorGL.uFeatherOn, featherOn);
		glUniform1f(compositorGL.uFeatherAmount, featherAmount);
		glUniform4f(compositorGL.uFeather, feather.x, feather.y, feather.z, feather.w);

		drawFullscreenQuad();
		glUseProgram(0);
	}

	void bindTarget(OpenGLFrameBuffer& fbo, int w, int h)
	{
		glBindFramebuffer(GL_FRAMEBUFFER, fbo.getFrameBufferID());
		glViewport(0, 0, w, h);
	}
}

// ==============================================================================
// CompositionRenderer
// ==============================================================================

void CompositionRenderer::updateActiveCues()
{
	jassert(MessageManager::getInstance()->isThisTheMessageThread());
	Array<Cue> cues;

	const auto addCue = [&cues](Sequence* sequence, VideoLayer& layer,
		VideoLayerClip* clip, VideoPlayerEngine* engine, float layerAlpha, uint64_t outputId,
		bool thumbnailOnly = false)
	{
		if (clip == nullptr || engine == nullptr) return;
		const auto filePath = engine->getFilePath();
		if (filePath.isEmpty()) return;

		Cue cue;
		cue.sequence = sequence;
		cue.layer = &layer;
		cue.clip = clip;
		cue.engine = engine;
		cue.filePath = filePath;
		cue.opacity = thumbnailOnly ? 0.0f
			: clip->getRenderOpacity() * layerAlpha * layer.getClipFadeFactor(clip);
		cue.scaleX = clip->getRenderScaleX();
		cue.scaleY = clip->getRenderScaleY();
		cue.xPercent = clip->getRenderXPercent();
		cue.yPercent = clip->getRenderYPercent();
		cue.blendMode = (int) clip->getBlendMode();
		cue.outputId = outputId;
		cue.thumbnailOnly = thumbnailOnly;

		const double sourceTime = engine->getPosition();
		// Thumbnail readbacks must not run on the play path (see renderLayers).
		if (engine->isFileLoaded() && !engine->isPlaying()
			&& filePath == clip->filePath->stringValue()
			&& sourceTime >= 0.0 && clip->needsThumbnail(sourceTime))
		{
			cue.thumbnailTime = sourceTime;
			cue.thumbnailSpacing = jmax(0.35, clip->clipDuration / 36.0);
			const WeakReference<VideoLayerClip> clipRef(clip);
			const WeakReference<Inspectable> layerRef(&layer);
			cue.cacheThumbnail = [clipRef, filePath, sourceTime, layerRef, thumbnailOnly](const Image& image)
			{
				if (auto* liveClip = clipRef.get(); liveClip != nullptr && liveClip->filePath->stringValue() == filePath)
				{
					liveClip->cacheThumbnail(sourceTime, image);
					if (thumbnailOnly)
					{
						if (auto* liveLayer = dynamic_cast<VideoLayer*>(layerRef.get()))
							liveLayer->finishProbePoster(liveClip);
					}
				}
			};
		}
		cues.add(std::move(cue));
	};

	if (auto* sm = ChataigneSequenceManager::getInstanceWithoutCreating())
	{
		for (auto* seq : sm->items) // top-most sequence first
		{
			if (seq == nullptr || seq->isClearing || seq->isBeingDestroyed
				|| seq->layerManager == nullptr || !seq->enabled->boolValue())
				continue;
			for (auto* layer : seq->layerManager->items) // top-most track first
			{
				auto* video = dynamic_cast<VideoLayer*>(layer);
				if (video == nullptr || video->isClearing || video->isBeingDestroyed
					|| !video->enabled->boolValue())
					continue;
				auto* chataigneLayer = dynamic_cast<ChataigneVideoLayer*>(video);
				const float layerAlpha = chataigneLayer != nullptr ? chataigneLayer->alpha->floatValue() : 1.0f;
				const uint64_t outputId = chataigneLayer != nullptr ? chataigneLayer->videoRouteId.load(std::memory_order_relaxed) : 0;

				VideoPlayerEngine* currentEngine = video->moviePlayer.get();
				VideoPlayerEngine* overlapEngine = video->overlapPlayer.get();
				if (chataigneLayer != nullptr)
				{
					if (chataigneLayer->clipUsesModule(video->currentClip.get())) currentEngine = chataigneLayer->getModulePlayer();
					if (chataigneLayer->clipUsesModule(video->overlapClip.get())) overlapEngine = chataigneLayer->getModuleOverlapPlayer();
				}

				// During an overlap the incoming clip sits above the outgoing clip.
				addCue(seq, *video, video->overlapClip.get(), overlapEngine, layerAlpha, outputId);
				addCue(seq, *video, video->currentClip.get(), currentEngine, layerAlpha, outputId);
				if (video->probeNeedsPoster
					&& video->pendingProbeClip != nullptr && !video->pendingProbeClip.wasObjectDeleted()
					&& video->probePlayer != nullptr)
				{
					addCue(seq, *video, video->pendingProbeClip.get(), video->probePlayer.get(),
						layerAlpha, outputId, true);
				}
			}
		}
	}

	const ScopedLock lock(activeCuesLock);
	activeCues.swapWith(cues);
}

void CompositionRenderer::clearActiveCues()
{
	const ScopedLock lock(activeCuesLock);
	activeCues.clear();
}

void CompositionRenderer::removePlayer(VideoPlayerEngine* player)
{
	const ScopedLock lock(activeCuesLock);
	activeCues.removeIf([player](const Cue& cue) { return cue.engine == player; });
}

static void renderLayers(const Array<CompositionRenderer::Cue>& cues)
{

	// Drop framebuffers of layers that are no longer active.
	{
		const ScopedLock l(layerFBOLock);

		for (auto it = layerFBOs.begin(); it != layerFBOs.end();)
		{
			bool found = false;
			for (auto& c : cues)
				if (c.engine == it->first) { found = true; break; }

			if (!found)
			{
				it->second->fbo.release();
				it = layerFBOs.erase(it);
			}
			else ++it;
		}
	}

	for (auto& c : cues)
	{
		VideoPlayerEngine* engine = c.engine;
		if (engine == nullptr) continue;

		// Only skip engines that are truly torn down (unload cleared the path).
		// After unload→load, shutdown flags can still be set until loadfile runs;
		// skipping those blocked setupGL and left Composition on the test card.
		auto* mpv = dynamic_cast<MPVPlayer*>(engine);
		if (mpv != nullptr)
		{
			if (mpv->getFilePath().isEmpty()
				&& (mpv->isShuttingDown() || mpv->isShutdownComplete()))
				continue;
		}

		// First time the holder context exists : create the engine's GL renderer.
		// MPVPlayer::setupGL internally triggers the pending file load.
		if (!engine->isGLInit())
			engine->setupGL();

		if (!engine->isGLInit()) continue;

		// Keep advanced-control alive while loadfile completes; without this
		// Windows can stay blank forever after "Deferring loadfile until GL is ready".
		if (!engine->isFileLoaded())
		{
			if (mpv != nullptr)
				mpv->tickGL();
			continue;
		}

		const int w = engine->getVideoWidth();
		const int h = engine->getVideoHeight();
		if (w <= 0 || h <= 0)
		{
			if (mpv != nullptr)
				mpv->tickGL();
			continue;
		}

		const ScopedLock l(layerFBOLock);

		std::unique_ptr<LayerFBO>& entry = layerFBOs[engine];
		if (entry == nullptr) entry.reset(new LayerFBO());

		const bool needsNewFBO = entry->fbo.getTextureID() == 0 || entry->fbo.getWidth() != w
			|| entry->fbo.getHeight() != h || entry->lastLoadedPath != c.filePath;
		if (needsNewFBO)
		{
			entry->lastLoadedPath = c.filePath;
			entry->thumbnailClip = nullptr;
			entry->lastThumbnailRequestTime = -1.0;
			entry->frameId = 0;
			entry->fbo.release();
			entry->fbo.initialise(VideoGLContext::getInstance()->context, w, h);
		}

		// Keep pumping mpv during seeks and pauses, but reuse the last texture
		// when there is no new frame instead of redrawing the video at 60 Hz.
		if (entry->fbo.getTextureID() == 0) continue;
		if (mpv == nullptr)
		{
			engine->renderGL(entry->fbo);
			entry->frameId = ++nextLayerFrameId;
		}
		else if (mpv->renderFrameGL(entry->fbo, needsNewFBO || entry->frameId == 0))
			entry->frameId = ++nextLayerFrameId;

		// Never glReadPixels during playback: a full-res readback on the holder
		// GL thread stalls compositing (video freezes, audio continues, then both
		// hitch when the pipeline catches up). Capture only while paused/scrubbing.
		if (c.cacheThumbnail && !engine->isPlaying())
		{
			if (entry->thumbnailClip != c.clip)
			{
				entry->thumbnailClip = c.clip;
				entry->lastThumbnailRequestTime = -1.0;
			}
			if (entry->lastThumbnailRequestTime < 0.0
				|| std::abs(c.thumbnailTime - entry->lastThumbnailRequestTime) >= c.thumbnailSpacing)
			{
				juce::HeapBlock<juce::PixelARGB> pixels((size_t) w * (size_t) h);
				if (entry->fbo.readPixels(pixels.getData(), { 0, 0, w, h }))
				{
					juce::Image image(juce::Image::ARGB, w, h, true);
					juce::Image::BitmapData data(image, juce::Image::BitmapData::writeOnly);
					for (int y = 0; y < h; ++y)
						std::memcpy(data.getLinePointer(y), pixels.getData() + (size_t) (h - 1 - y) * (size_t) w,
							(size_t) w * sizeof(juce::PixelARGB));
					juce::MessageManager::callAsync([cacheThumbnail = c.cacheThumbnail, image]()
						{
						cacheThumbnail(image);
						});
					entry->lastThumbnailRequestTime = c.thumbnailTime;
				}
			}
		}
	}
}

// ==============================================================================
// Test card
// ==============================================================================
//
// The layout is the 1920x1080 reference design : a 16x9 checkerboard with a fine
// black grid on top of it, both diagonals, five white circles, a greyscale ramp
// on the right, a colour ramp on the left, the resolution of the monitor the card
// runs on, the logo and the wordmark. Everything is expressed in reference pixels
// and mapped onto whatever the output surface actually is.
//
// Only the colour ramp scrolls and only the clock ticks, so the layer is split in
// three : a full-size static bake (rebuilt when the geometry changes), a narrow
// ramp strip stretched over the bar, and a clock strip. Nothing is rasterised at
// full resolution per frame.

namespace TestCard
{
	constexpr float designW = 1920.0f;
	constexpr float designH = 1080.0f;
	constexpr float cell = 120.0f; // checkerboard cell, also the grid pitch

	constexpr float barX = 192.0f, barY = 162.0f, barW = 128.0f, barH = 756.0f;
	constexpr float greyBarX = 1600.0f;

	constexpr float sweepBand = 0.35f;

	// Maps reference coordinates onto the surface. X and Y scale independently so
	// the card always fills the frame whatever the output aspect is.
	struct Layout
	{
		float sx = 1.0f, sy = 1.0f;

		explicit Layout (int w, int h)
		{
			sx = (float) w / designW;
			sy = (float) h / designH;
		}

		juce::Rectangle<float> box (float x, float y, float w, float h) const
		{
			return { x * sx, y * sy, w * sx, h * sy };
		}

		// Strokes must stay at least one pixel wide.
		float scale (float v) const { return jmax (1.0f, v * (sx + sy) * 0.5f); }

		// Fonts follow the frame height, which is what the design is built on.
		float fontSize (float v) const { return jmax (1.0f, v * sy); }
	};

	struct Stop { float offset; juce::Colour colour; };

	// Piecewise-linear ramp lookup, t in 0..1.
	juce::Colour sampleRamp (const Stop* stops, int numStops, float t)
	{
		if (t <= stops[0].offset)
			return stops[0].colour;

		for (int i = 1; i < numStops; ++i)
		{
			if (t <= stops[i].offset)
			{
				const float span = stops[i].offset - stops[i - 1].offset;
				const float f = span > 0.0f ? (t - stops[i - 1].offset) / span : 0.0f;
				return stops[i - 1].colour.interpolatedWith (stops[i].colour, f);
			}
		}

		return stops[numStops - 1].colour;
	}

	const Stop colourStops[] = {
		{ 0.000f, juce::Colour(0xffff0000) },
		{ 0.167f, juce::Colour(0xffff7f00) },
		{ 0.333f, juce::Colour(0xffffff00) },
		{ 0.500f, juce::Colour(0xff00ff00) },
		{ 0.667f, juce::Colour(0xff00ffff) },
		{ 0.833f, juce::Colour(0xff0000ff) },
		{ 1.000f, juce::Colour(0xff8b00ff) },
	};
	constexpr int numColourStops = (int) (sizeof (colourStops) / sizeof (colourStops[0]));

	const Stop greyStops[] = {
		{ 0.0f, juce::Colours::white },
		{ 1.0f, juce::Colours::black },
	};
	constexpr int numGreyStops = 2;

	struct Circle { float x, y, w, h; };

	const Circle circles[] = {
		{ 1.0f, 1.0f, 140.0f, 140.0f }, // corners
		{ 1779.0f, 1.0f, 140.0f, 140.0f },
		{ 1.0f, 939.0f, 140.0f, 140.0f },
		{ 1779.0f, 939.0f, 140.0f, 140.0f },
		{ 420.0f, 0.0f, 1080.0f, 1080.0f }, // centre
	};
	constexpr int numCircles = (int) (sizeof (circles) / sizeof (circles[0]));

	void drawCheckerboard (juce::Graphics& g, const Layout& l, int w, int h)
	{
		// The dark squares are the base, the light ones are painted on top.
		g.setColour (juce::Colour(0xff6e6e6e));
		g.fillRect (juce::Rectangle<float> (0.0f, 0.0f, (float) w, (float) h));

		g.setColour (juce::Colour(0xffb4b4b4));
		const int cols = (int) std::ceil (designW / cell);
		const int rows = (int) std::ceil (designH / cell);

		for (int y = 0; y < rows; ++y)
			for (int x = 0; x < cols; ++x)
				if (((x + y) & 1) == 0)
					g.fillRect (l.box ((float) x * cell, (float) y * cell, cell, cell));
	}

	void drawGrid (juce::Graphics& g, const Layout& l)
	{
		g.setColour (juce::Colours::black);

		for (int i = 0; ; ++i)
		{
			const float x = -1.5f + (float) i * cell;
			if (x > designW) break;
			g.fillRect (l.box (x, 0.0f, 3.0f, designH));
		}

		for (int i = 0; ; ++i)
		{
			const float y = -1.5f + (float) i * cell;
			if (y > designH) break;
			g.fillRect (l.box (0.0f, y, designW, 3.0f));
		}
	}

	void drawDiagonals (juce::Graphics& g, const Layout& l, int w, int h)
	{
		g.setColour (juce::Colours::white);
		const auto stroke = juce::PathStrokeType (l.scale (3.0f));

		juce::Path down, up;
		down.startNewSubPath (0.0f, 0.0f);
		down.lineTo ((float) w, (float) h);
		up.startNewSubPath (0.0f, (float) h);
		up.lineTo ((float) w, 0.0f);
		g.strokePath (down, stroke);
		g.strokePath (up, stroke);
	}

	void drawCircles (juce::Graphics& g, const Layout& l)
	{
		g.setColour (juce::Colours::white);

		for (int i = 0; i < numCircles; ++i)
			g.drawEllipse (l.box (circles[i].x, circles[i].y, circles[i].w, circles[i].h), l.scale (3.0f));
	}

	void drawRamp (juce::Graphics& g, const juce::Rectangle<float>& r,
		const Stop* stops, int numStops, float phase)
	{
		const int rows = jmax (2, (int) std::ceil (r.getHeight()));

		for (int i = 0; i < rows; ++i)
		{
			const float t = (float) i / (float) (rows - 1);
			g.setColour (sampleRamp (stops, numStops, phase + t));

			const float y0 = r.getY() + r.getHeight() * (float) i / (float) rows;
			const float y1 = r.getY() + r.getHeight() * (float) (i + 1) / (float) rows;
			g.fillRect (juce::Rectangle<float> (r.getX(), y0, r.getWidth(), y1 - y0 + 1.0f));
		}
	}

	void drawGreyRamp (juce::Graphics& g, const Layout& l)
	{
		const auto r = l.box (greyBarX, barY, barW, barH);
		drawRamp (g, r, greyStops, numGreyStops, 0.0f);

		g.setColour (juce::Colours::black);
		g.drawRect (r, l.scale (1.0f));
	}

	// Static colour ramp, exactly the reference design.
	void drawColourRamp (juce::Graphics& g, const Layout& l)
	{
		const auto r = l.box (barX, barY, barW, barH);
		drawRamp (g, r, colourStops, numColourStops, 0.0f);

		g.setColour (juce::Colours::black);
		g.drawRect (r, l.scale (1.0f));
	}

	void drawWordmark (juce::Graphics& g, const Layout& l)
	{
		const auto r = l.box (715.0f, 470.0f, 490.0f, 90.0f);
		g.setFont (juce::Font (l.fontSize (96.0f), juce::Font::bold));

		// Eight black copies ring the white label so it reads on any cell.
		const float o = l.scale (3.0f);
		constexpr int dx[] = { -1, 1, 0, 0, -1, 1, -1, 1 };
		constexpr int dy[] = { 0, 0, -1, 1, -1, -1, 1, 1 };

		g.setColour (juce::Colours::black);
		for (int i = 0; i < 8; ++i)
			g.drawText ("Chataigne", r.translated ((float) dx[i] * o, (float) dy[i] * o),
				juce::Justification::centred, false);

		g.setColour (juce::Colours::white);
		g.drawText ("Chataigne", r, juce::Justification::centred, false);
	}

	void drawLogo (juce::Graphics& g, const Layout& l)
	{
		const juce::Image logo = juce::ImageCache::getFromMemory (BinaryData::icon_png, BinaryData::icon_pngSize);
		if (logo.isValid())
			g.drawImage (logo, l.box (715.0f, 40.0f, 490.3722534f, 494.9051514f));
	}

	void drawResolution (juce::Graphics& g, const Layout& l, const juce::String& label)
	{
		if (label.isEmpty()) return;

		g.setFont (juce::Font (l.fontSize (44.0f)));
		g.setColour (juce::Colours::white);
		g.drawText (label, l.box (715.0f, 630.0f, 490.0f, 60.0f), juce::Justification::centred, false);
	}

	// Everything that stays put while the card is on screen.
	juce::Image buildStaticLayer (int w, int h, const juce::String& resolutionLabel)
	{
		juce::Image img (juce::Image::ARGB, jmax (1, w), jmax (1, h), true);
		juce::Graphics g (img);
		const Layout l (img.getWidth(), img.getHeight());

		drawCheckerboard (g, l, img.getWidth(), img.getHeight());
		drawGrid (g, l);
		drawDiagonals (g, l, img.getWidth(), img.getHeight());
		drawCircles (g, l);
		drawGreyRamp (g, l);
		drawColourRamp (g, l);
		drawResolution (g, l, resolutionLabel);
		drawLogo (g, l);
		drawWordmark (g, l);

		return img;
	}

	// Diagonal white gradient used as a light sweep : white toward the leading
	// edge, fading to fully transparent across the band. `travel` is the band
	// centre along the normalised top-left -> bottom-right diagonal, `fade` its
	// overall opacity, so the caller drives both from the animation clock.
	juce::Image buildSweepLayer (int w, int h, float travel, float fade)
	{
		const int tw = juce::jlimit (128, 640, w / 4);
		const int th = juce::jlimit (128, 360, h / 4);

		juce::Image img (juce::Image::ARGB, tw, th, true);
		juce::Image::BitmapData bd (img, juce::Image::BitmapData::readWrite);

		for (int y = 0; y < th; ++y)
		{
			const double v = ((double) y + 0.5) / (double) th;
			juce::PixelARGB* line = reinterpret_cast<juce::PixelARGB*> (bd.getLinePointer (y));

			for (int x = 0; x < tw; ++x)
			{
				const double u = ((double) x + 0.5) / (double) tw;
				const double d = (u + v) * 0.5;
				const double dist = std::fabs (d - (double) travel);

				if (dist >= (double) sweepBand)
				{
					line[x] = juce::PixelARGB (0, 0, 0, 0);
					continue;
				}

				const double weight = (1.0 - dist / (double) sweepBand) * (double) fade;
				const auto a = (uint8) juce::jlimit (0, 255, (int) (weight * 255.0));

				// Premultiplied white : the compositor expects premultiplied RGB.
				line[x] = juce::PixelARGB (a, a, a, a);
			}
		}

		return img;
	}

	juce::Image buildClockLayer (int w, int h, const juce::String& text)
	{
		juce::Image img (juce::Image::ARGB, jmax (1, w), jmax (1, h), true);
		juce::Graphics g (img);

		// 52 reference px over a 70 px tall box.
		g.setFont (juce::Font (jmax (1.0f, 52.0f * (float) img.getHeight() / 70.0f), juce::Font::bold));
		g.setColour (juce::Colours::white);
		g.drawText (text, juce::Rectangle<float> (0.0f, 0.0f, (float) img.getWidth(), (float) img.getHeight()),
			juce::Justification::centred, false);

		return img;
	}
}

// ==============================================================================
// CompositionSurface
// ==============================================================================

namespace
{
	// The registry doesn't own Components. Each render takes a strong
	// snapshot so closing an output never waits for a GL readback.
	std::vector<std::weak_ptr<CompositionRenderer::CompositionSurface>> shownSurfaces;
	juce::CriticalSection surfacesLock;
	std::atomic<bool> displayLinkPacing { false };
	std::vector<std::unique_ptr<CompositionRenderer::CompositionSurface>> retiredSurfaces;
	juce::CriticalSection retiredSurfacesLock;
}

void CompositionRenderer::prepareDeferredPlayerGL()
{
	auto* sm = ChataigneSequenceManager::getInstanceWithoutCreating();
	if (sm == nullptr) return;
	if (Engine::mainEngine != nullptr && Engine::mainEngine->isClearing) return;

	auto trySetup = [](VideoPlayerEngine* engine)
	{
		if (engine == nullptr) return;
		if (engine->getFilePath().isEmpty()) return;
		// Do not gate setupGL on shutdown flags: a pending load after unload must
		// still create the render context (flags are cleared in load/loadFile).
		if (!engine->isGLInit())
			engine->setupGL();
		// Pump mpv advanced-control even before FILE_LOADED, otherwise the
		// decoder core can stall waiting for render_context_update.
		if (engine->isGLInit() && !engine->isFileLoaded())
			if (auto* mpv = dynamic_cast<MPVPlayer*>(engine))
				mpv->tickGL();
	};

	for (auto* seq : sm->items)
	{
		if (seq == nullptr || seq->isClearing || seq->isBeingDestroyed
			|| seq->layerManager == nullptr)
			continue;
		for (auto* layer : seq->layerManager->items)
		{
			auto* video = dynamic_cast<VideoLayer*>(layer);
			if (video == nullptr || video->isClearing || video->isBeingDestroyed) continue;
			trySetup(video->moviePlayer.get());
			trySetup(video->overlapPlayer.get());
		}
	}
}

void CompositionRenderer::renderFrame()
{
	// Prefetch / insert can queue loadfile before the first GL frame. Create
	// mpv render contexts here so deferred loads are not stuck forever.
	prepareDeferredPlayerGL();

	Array<Cue> cues;
	{
		const ScopedLock lock(activeCuesLock);
		cues = activeCues;
	}

	// report_swap is the clock for display-desync. Without a display link the
	// players stay on desync and must not hear a swap report.
	if (displayLinkPacing.load(std::memory_order_relaxed))
		if (auto* timers = MPVTimers::getInstanceWithoutCreating())
			timers->reportPresentedFrames();

	renderLayers(cues);

	Array<CompositionSurface::Ptr> surfaces;
	{
		const juce::ScopedLock l(surfacesLock);
		for (const auto& entry : shownSurfaces)
			if (auto surface = entry.lock())
				surfaces.add(std::move(surface));
	}
	for (const auto& surface : surfaces)
		surface->renderSurfaceGL(cues);
}

void CompositionRenderer::releaseGLResources()
{
	layerFBOs.clear();
	for (const auto program : { compositorGL.program, warpGL.program, homographyGL.program })
		if (program != 0) glDeleteProgram(program);
	compositorGL = {};
	warpGL = {};
	homographyGL = {};

	const ScopedLock lock(surfacesLock);
	for (const auto& entry : shownSurfaces)
		if (auto surface = entry.lock())
			surface->releaseResourcesGL();
}

void CompositionRenderer::drainRetiredSurfaces()
{
	std::vector<std::unique_ptr<CompositionSurface>> surfaces;
	{
		const ScopedLock lock(retiredSurfacesLock);
		surfaces.swap(retiredSurfaces);
	}
}

CompositionRenderer::CompositionSurface::Ptr CompositionRenderer::CompositionSurface::create(VideoGLContext* holder, Presentation mode)
{
	auto surface = Ptr(new CompositionSurface(holder, mode), [](CompositionSurface* s)
	{
		auto* mm = MessageManager::getInstanceWithoutCreating();
		if (mm != nullptr && !mm->isThisTheMessageThread())
		{
			// The renderer can drop the last reference after the UI closed.
			// Hand ownership back to the message thread for JUCE destruction.
			{
				const ScopedLock lock(retiredSurfacesLock);
				retiredSurfaces.emplace_back(s);
			}
			MessageManager::callAsync([] { drainRetiredSurfaces(); });
			return;
		}
		delete s;
	});
	surface->self = surface;
	return surface;
}

CompositionRenderer::CompositionSurface::CompositionSurface(VideoGLContext* holder, Presentation mode) :
	vidHolder(holder),
	presentation(mode)
{
	setOpaque(true);
	settings.blackBackground = true;
	settings.featherEnabled = false;
}

CompositionRenderer::CompositionSurface::~CompositionSurface()
{
	hideGL();
	// No render snapshot can still be using these targets. Don't delete GPU
	// objects on the message thread or block the message thread waiting for GL.
	if (auto* holder = VideoGLContext::getInstanceWithoutCreating(); glTargets != nullptr && holder != nullptr
		&& holder == vidHolder && holder->getRawContext() != nullptr)
	{
		auto retired = std::shared_ptr<GLTargets>(std::move(glTargets));
		holder->callOnGLThread([retired](OpenGLContext&) { retired->release(); }, false);
	}
}

void CompositionRenderer::CompositionSurface::showGL()
{
	if (isShown.exchange(true)) return;

	{
		const ScopedLock l(surfacesLock);
		shownSurfaces.push_back(self);
	}

	if (vidHolder != nullptr) vidHolder->retainRendering();

	if (uiRepaintEnabled && presentation == Presentation::buffered && !displayLinkPacing.load(std::memory_order_relaxed))
		startTimerHz(jlimit(1, 60, 1000 / jmax(1, getReadbackIntervalMs())));
}

void CompositionRenderer::CompositionSurface::hideGL()
{
	if (!isShown.exchange(false)) return;

	stopTimer();

	{
		const ScopedLock l(surfacesLock);
		shownSurfaces.erase(std::remove_if(shownSurfaces.begin(), shownSurfaces.end(), [this](const auto& entry)
		{
			return entry.expired() || (!entry.owner_before(self) && !self.owner_before(entry));
		}), shownSurfaces.end());
	}

	cancelPendingUpdate();
	if (isShowing()) repaint();

	if (vidHolder != nullptr)
	{
		// Release the targets after any frame that already captured this surface.
		// The holder drains queued GL work before detaching its context.
		if (vidHolder->getRawContext() != nullptr)
			if (auto surface = self.lock())
				vidHolder->callOnGLThread([surface](OpenGLContext&)
				{
					if (!surface->isShown.load()) surface->releaseResourcesGL();
				}, false);

		vidHolder->releaseRendering();
	}
}

void CompositionRenderer::CompositionSurface::releaseResourcesGL()
{
	if (glTargets != nullptr)
	{
		glTargets->release();
		glTargets.reset();
	}

	hasPublishedDisplayFrame = false;
	lastReadbackTime = 0;
	const ScopedLock lock(imageLock);
	latestImage = {};
	displayBackImage = {};
	pixelBuffer.free();
	pixelCapacity = 0;
	pixelWidth = pixelHeight = pixelRowBytes = 0;
}

void CompositionRenderer::CompositionSurface::GLTargets::release()
{
	pingFB.release();
	pongFB.release();
	const GLuint textures[] { testCardStaticTexture, testCardSweepTexture, testCardClockTexture };
	glDeleteTextures(3, textures);
	testCardStaticTexture = testCardSweepTexture = testCardClockTexture = 0;
}

// Holder GL thread : bakes the static part of the card once, then composites the
// diagonal white sweep and the clock over it on every frame.
void CompositionRenderer::CompositionSurface::renderTestCardGL(const SceneSettings& scene, OpenGLFrameBuffer*& src,
	OpenGLFrameBuffer& ping, OpenGLFrameBuffer& pong, int w, int h)
{
	auto& testCardStaticTexture = glTargets->testCardStaticTexture;
	auto& testCardSweepTexture = glTargets->testCardSweepTexture;
	auto& testCardClockTexture = glTargets->testCardClockTexture;
	if (w <= 0 || h <= 0) return;

	const String resolution = scene.testCardMonitorWidth > 0 && scene.testCardMonitorHeight > 0
		? String (scene.testCardMonitorWidth) + " x " + String (scene.testCardMonitorHeight)
		: String (w) + " x " + String (h);

	// JUCE ARGB images are stored premultiplied as BGRA on little-endian, so a
	// GL_RGBA upload would swap red and blue : the logo would come out blue.
	const auto upload = [] (GLuint& texture, const juce::Image& src)
	{
		if (! src.isValid()) return;

		const juce::Image rgba = src.convertedToFormat (juce::Image::ARGB);
		const juce::Image::BitmapData bd (rgba, juce::Image::BitmapData::readOnly);

		if (texture == 0) glGenTextures (1, &texture);
		glBindTexture (GL_TEXTURE_2D, texture);
		glPixelStorei (GL_UNPACK_ALIGNMENT, 4);
		glTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, bd.width, bd.height, 0, GL_BGRA, GL_UNSIGNED_BYTE, bd.data);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
	};

	const auto pass = [&] (GLuint texture, const juce::Rectangle<float>& r)
	{
		if (texture == 0 || r.getWidth() <= 0.5f || r.getHeight() <= 0.5f) return;

		OpenGLFrameBuffer* dst = (src == &ping) ? &pong : &ping;
		bindTarget (*dst, w, h);
		renderPass (texture, src->getTextureID(),
			r.getX() / (float) w, r.getY() / (float) h,
			r.getRight() / (float) w, r.getBottom() / (float) h,
			1.0f, 0, 0, 0, 0.0f, FeatherVec{ 0, 0, 0, 0 });
		src = dst;
	};

	// 1) Static bake : checkerboard, grid, diagonals, circles, greyscale ramp,
	//    colour ramp, resolution, logo, wordmark.
	if (testCardStaticTexture == 0 || testCardStaticWidth != w || testCardStaticHeight != h
		|| testCardStaticLabel != resolution)
	{
		const auto base = TestCard::buildStaticLayer (w, h, resolution);
		upload (testCardStaticTexture, base);

		if (base.isValid())
		{
			testCardStaticWidth = base.getWidth();
			testCardStaticHeight = base.getHeight();
			testCardStaticLabel = resolution;
		}
	}

	if (testCardStaticTexture == 0) return;

	pass (testCardStaticTexture, juce::Rectangle<float> (0.0f, 0.0f, (float) w, (float) h));

	const TestCard::Layout l (w, h);

	// 2) Diagonal white gradient sweeping once every 10 s : it enters at the top
	//    left, crosses to the bottom right, fading in and out on the way.
	{
		constexpr double sweepCycleMs = 10000.0;
		const double p = std::fmod ((double) juce::Time::getMillisecondCounter(), sweepCycleMs) / sweepCycleMs;

		const auto travel = (float) (-TestCard::sweepBand + p * (1.0 + 2.0 * TestCard::sweepBand));
		const auto fade = (float) std::sin (juce::MathConstants<double>::pi * p);

		upload (testCardSweepTexture, TestCard::buildSweepLayer (w, h, travel, fade));
		pass (testCardSweepTexture, juce::Rectangle<float> (0.0f, 0.0f, (float) w, (float) h));
	}

	// 3) Clock : only re-uploaded when the printed second changes.
	{
		const auto r = l.box (715.0f, 740.0f, 490.0f, 70.0f);
		const auto rw = (int) r.getWidth();
		const auto rh = (int) r.getHeight();
		const String clock = juce::Time::getCurrentTime().formatted ("%H:%M:%S");

		if (testCardClockTexture == 0 || testCardClockLabel != clock
			|| testCardClockWidth != rw || testCardClockHeight != rh)
		{
			upload (testCardClockTexture, TestCard::buildClockLayer (rw, rh, clock));

			testCardClockWidth = rw;
			testCardClockHeight = rh;
			testCardClockLabel = clock;
		}

		pass (testCardClockTexture, r);
	}
}

void CompositionRenderer::CompositionSurface::paint(juce::Graphics& g)
{
	Image img = isShown.load() ? getLatestImage() : Image{};
#if JUCE_WINDOWS
	if (presentation == Presentation::display)
	{
		auto& context = g.getInternalContext();
		const float scale = context.getPhysicalPixelScaleFactor();
		if (scale > 0.0f && dynamic_cast<LowLevelGraphicsSoftwareRenderer*>(&context) != nullptr)
		{
			const auto w = (uint32) std::ceil((float) getWidth() * scale);
			const auto h = (uint32) std::ceil((float) getHeight() * scale);
			displayPaintSize.store((uint64_t(w) << 32) | h, std::memory_order_relaxed);
			if (img.isValid() && img.getWidth() == (int) w && img.getHeight() == (int) h)
			{
				// The frame is already at device resolution. Cancel the paint
				// scale and permit rounding fractional origins to a pixel so the
				// RGB-to-RGB software renderer can copy complete rows.
				const Graphics::ScopedSaveState saveState(g);
				g.setImageResamplingQuality(Graphics::lowResamplingQuality);
				g.drawImageTransformed(Image(new OpaqueDisplayImage(std::move(img))), AffineTransform::scale(1.0f / scale));
				return;
			}
		}
		else
			displayPaintSize.store(0, std::memory_order_relaxed);
	}
#endif
	if (img.isValid())
		g.drawImage(img, getLocalBounds().toFloat());
	else
		g.fillAll(getSceneSettings().blackBackground ? Colours::black : Colour::greyLevel(0.08f));
}

void CompositionRenderer::CompositionSurface::setSceneSettings(const SceneSettings& scene)
{
	const ScopedLock l(settingsLock);
	settings = scene;
}

CompositionRenderer::SceneSettings CompositionRenderer::CompositionSurface::getSceneSettings() const
{
	const ScopedLock l(settingsLock);
	return settings;
}

void CompositionRenderer::CompositionSurface::resized()
{
	logicalSize.store((uint64_t(uint32(getWidth())) << 32) | uint32(getHeight()), std::memory_order_relaxed);
}

void CompositionRenderer::CompositionSurface::setReadbackIntervalMs(int ms)
{
	readbackIntervalMs.store(jlimit(8, 250, ms), std::memory_order_relaxed);
}

int CompositionRenderer::CompositionSurface::getReadbackIntervalMs() const
{
	return readbackIntervalMs.load(std::memory_order_relaxed);
}

void CompositionRenderer::CompositionSurface::setUIRepaintEnabled(bool enabled)
{
	uiRepaintEnabled = enabled;
	if (!enabled)
		stopTimer();
	else if (isShown && presentation == Presentation::buffered && !displayLinkPacing.load(std::memory_order_relaxed))
		startTimerHz(jlimit(1, 60, 1000 / jmax(1, getReadbackIntervalMs())));
}

void CompositionRenderer::CompositionSurface::timerCallback()
{
	// Repaint at a capped rate ; paint() picks up whatever image the holder
	// thread read back most recently.
	if (uiRepaintEnabled)
		repaint();
}

void CompositionRenderer::CompositionSurface::handleAsyncUpdate()
{
	if (isShown && uiRepaintEnabled)
		repaint();
}

void CompositionRenderer::CompositionSurface::publishDisplayFrame(int w, int h)
{
	const size_t rowBytes = (size_t) w * 4;
	// Never overwrite an image that a paint already acquired, even if it
	// is no longer the published image.
	if (displayBackImage.getWidth() != w || displayBackImage.getHeight() != h
		|| displayBackImage.getReferenceCount() != 1)
		displayBackImage = Image(Image::ARGB, w, h, false, SoftwareImageType{});

	const size_t bytes = rowBytes * (size_t) h;
	if (pixelCapacity < bytes)
	{
		pixelBuffer.malloc(bytes);
		pixelCapacity = bytes;
	}
	glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, pixelBuffer.getData());

	{
		// Flip once here so fullscreen paint can take JUCE's ordinary blit
		// path rather than performing a transformed draw on the UI thread.
		Image::BitmapData pixels(displayBackImage, Image::BitmapData::writeOnly);
		jassert((size_t) pixels.lineStride == rowBytes);
		for (int y = 0; y < h; ++y)
			std::memcpy(pixels.getLinePointer(y), pixelBuffer.getData() + (size_t) (h - 1 - y) * rowBytes, rowBytes);
	}

	{
		const ScopedLock l(imageLock);
		std::swap(latestImage, displayBackImage);
	}
	imageGeneration.fetch_add(1, std::memory_order_release);
	// The display link paints on the refresh. Without one, coalesce onto the
	// message thread so a busy UI still shows the newest frame.
	if (!displayLinkPacing.load(std::memory_order_relaxed))
		triggerAsyncUpdate();
}

static bool sameDisplayScene(const CompositionRenderer::SceneSettings& a, const CompositionRenderer::SceneSettings& b)
{
	const auto flags = [](const auto& s)
	{
		return std::tie(s.blackBackground, s.testCard, s.featherEnabled, s.cornerCorrection, s.meshWarp);
	};
	if (flags(a) != flags(b)) return false;
	const auto feather = [](const auto& s)
	{
		return std::tie(s.featherAmount, s.featherLeft, s.featherRight, s.featherTop, s.featherBottom);
	};
	if (a.featherEnabled && feather(a) != feather(b)) return false;
	if (!a.cornerCorrection && !a.meshWarp) return true;
	const auto samePoints = [](const auto& x, const auto& y) { return std::equal(std::begin(x), std::end(x), std::begin(y)); };
	if (!samePoints(a.cornerTL, b.cornerTL) || !samePoints(a.cornerTR, b.cornerTR)
		|| !samePoints(a.cornerBR, b.cornerBR) || !samePoints(a.cornerBL, b.cornerBL)) return false;
	return !a.meshWarp || (a.meshWarpMode == b.meshWarpMode && a.meshCols == b.meshCols && a.meshRows == b.meshRows
		&& a.meshPointsValid == b.meshPointsValid && samePoints(a.meshPoints, b.meshPoints));
}

void CompositionRenderer::CompositionSurface::renderSurfaceGL(const Array<Cue>& cues)
{
	if (!isShown.load(std::memory_order_relaxed)) return;
	const auto size = logicalSize.load(std::memory_order_relaxed);
	int w = (int) (size >> 32);
	int h = (int) (uint32) size;
	if (w <= 0 || h <= 0) return;
#if JUCE_WINDOWS
	if (presentation == Presentation::display)
	{
		const auto physicalSize = displayPaintSize.load(std::memory_order_relaxed);
		if (physicalSize != 0)
		{
			w = (int) (physicalSize >> 32);
			h = (int) (uint32) physicalSize;
		}
	}
#endif

	// Without a display link every buffered surface keeps its readback cap,
	// including the preview. With one, on-screen surfaces follow the holder
	// and only network outputs keep the cap.
	if (presentation == Presentation::buffered
		&& !(displayLinkPacing.load(std::memory_order_relaxed) && uiRepaintEnabled))
	{
		const uint32 now = (uint32) Time::getMillisecondCounter();
		const uint32 minInterval = (uint32) jmax(8, readbackIntervalMs.load(std::memory_order_relaxed));
		if (lastReadbackTime != 0 && now - lastReadbackTime < minInterval) return;
		lastReadbackTime = now;
	}

	if (vidHolder == nullptr) return;

	const auto scene = getSceneSettings();
	const auto sequence = sequenceFilter.load(std::memory_order_relaxed);
	const auto videoLayer = layerFilter.load(std::memory_order_relaxed);
	const auto destination = outputFilter.load(std::memory_order_relaxed);
	const auto locked = lockOutputFilter.load(std::memory_order_relaxed);
	currentLayers.clearQuick();
	// Collect the visible layer inputs, bottom-most first.
	for (int i = cues.size() - 1; i >= 0; --i)
	{
		const Cue& cue = cues[i];
		if ((sequence != nullptr && cue.sequence != sequence)
			|| (videoLayer != nullptr && cue.layer != videoLayer))
			continue;
		if (locked)
		{
			if (destination == 0 || cue.outputId != destination)
				continue;
		}
		else if (destination != 0 && cue.outputId != destination)
		{
			continue;
		}

		if (cue.thumbnailOnly) continue;

		VideoPlayerEngine* engine = cue.engine;
		if (engine == nullptr || !engine->isGLInit() || !engine->isFileLoaded()) continue;
		if (auto* mpv = dynamic_cast<MPVPlayer*>(engine))
		{
			if (mpv->getFilePath().isEmpty()
				&& (mpv->isShuttingDown() || mpv->isShutdownComplete()))
				continue;
		}

		const int vw = engine->getVideoWidth();
		const int vh = engine->getVideoHeight();
		if (vw <= 0 || vh <= 0) continue;

		GLuint layerTex = 0;
		uint64_t frameId = 0;
		{
			const ScopedLock l(layerFBOLock);
			auto it = layerFBOs.find(engine);
			if (it == layerFBOs.end()) continue;
			layerTex = it->second->fbo.getTextureID();
			frameId = it->second->frameId;
		}
		if (layerTex == 0 || frameId == 0) continue;

		// Transform, exactly like the CPU version : fit-to-screen, then clip scale
		// and X/Y offset in percent of the surface.
		const float scale = jmin((float) w / (float) vw, (float) h / (float) vh);
		float dw = vw * scale * cue.scaleX;
		float dh = vh * scale * cue.scaleY;
		float dx = (w - dw) * 0.5f + w * (cue.xPercent / 100.0f);
		float dy = (h - dh) * 0.5f + h * (cue.yPercent / 100.0f);

		currentLayers.add(CompositedLayer{ frameId, layerTex, { dx / w, dy / h, dw / w, dh / h }, cue.opacity, cue.blendMode });
	}

	// A repeated video frame needs neither another readback nor another
	// fullscreen paint. Edits, animated test cards and layer changes still
	// present immediately. Network outputs keep their configured cadence.
	if (uiRepaintEnabled && hasPublishedDisplayFrame && !scene.testCard
		&& w == fbWidth && h == fbHeight && currentLayers == publishedLayers && sameDisplayScene(scene, publishedScene))
		return;

	if (glTargets == nullptr)
		glTargets = std::make_unique<GLTargets>();
	auto& pingFB = glTargets->pingFB;
	auto& pongFB = glTargets->pongFB;
	if (pingFB.getTextureID() == 0 || pongFB.getTextureID() == 0 || pingFB.getWidth() != w || pingFB.getHeight() != h)
	{
		pingFB.release();
		pongFB.release();
		if (!pingFB.initialise(vidHolder->context, w, h) || !pongFB.initialise(vidHolder->context, w, h)) return;
	}

	fbWidth = w;
	fbHeight = h;
	compositorGL.ensure();

	// 1) Clear the first target to the opaque background.
	bindTarget(pingFB, w, h);
	Colour bg = scene.blackBackground ? Colours::black : Colour::greyLevel(0.08f);
	glClearColor(bg.getFloatRed(), bg.getFloatGreen(), bg.getFloatBlue(), 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	// 2) Composite the layers.
	OpenGLFrameBuffer* src = &pingFB;
	OpenGLFrameBuffer* dst = &pongFB;
	for (const auto& layer : currentLayers)
	{
		bindTarget(*dst, w, h);
		renderPass(layer.texture, src->getTextureID(),
			layer.bounds.getX(), layer.bounds.getY(), layer.bounds.getRight(), layer.bounds.getBottom(),
			layer.opacity, layer.blendMode,
			1, // layer FBOs : image top at v=1
			0, 0, FeatherVec{ 0, 0, 0, 0 });

		std::swap(src, dst);
	}

	// 3) Optional test card on top : the static bake, then the scrolling colour
	//    ramp and the clock, refreshed every frame.
	if (scene.testCard)
	{
		renderTestCardGL(scene, src, pingFB, pongFB, w, h);
	}

	// 4) Optional feather on top of the final composite.
	if (scene.featherEnabled)
	{
		FeatherVec feather{ 0, 0, 0, 0 };
		feather.x = scene.featherLeft / 100.0f;
		feather.y = scene.featherRight / 100.0f;
		feather.z = scene.featherTop / 100.0f;
		feather.w = scene.featherBottom / 100.0f;

		OpenGLFrameBuffer* featherDst = (src == &pingFB) ? &pongFB : &pingFB;
		bindTarget(*featherDst, w, h);
		renderPass(src->getTextureID(), src->getTextureID(),
			0, 0, 1, 1,
			1.0f,
			0,
			1, // composite FBO : image top at v=1
			1, scene.featherAmount, feather);

		src = featherDst;
	}

	// 5) Optional corner / mesh warp: redraw the composite into a black frame
	//    through a deformed textured mesh (output-window mapping).
	const bool warpEnabled = scene.cornerCorrection || scene.meshWarp;
	if (warpEnabled)
	{
		OpenGLFrameBuffer* warpDst = (src == &pingFB) ? &pongFB : &pingFB;
		bindTarget(*warpDst, w, h);
		glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
		glClear(GL_COLOR_BUFFER_BIT);

		glActiveTexture(GL_TEXTURE0);
		glBindTexture(GL_TEXTURE_2D, src->getTextureID());
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

		drawWarpedMesh(scene);
		src = warpDst;
	}

	// 6) Publish the final composite for display or downstream consumers.
	glBindFramebuffer(GL_FRAMEBUFFER, src->getFrameBufferID());
	glPixelStorei(GL_PACK_ALIGNMENT, 4);
	if (presentation == Presentation::display)
	{
		publishDisplayFrame(w, h);
		publishedLayers.swapWith(currentLayers);
		publishedScene = scene;
		hasPublishedDisplayFrame = true;
	}
	else
	{
		const GLsizei rowBytes = w * 4;
		const size_t bytes = (size_t) rowBytes * (size_t) h;
		if (pixelCapacity < bytes)
		{
			pixelBuffer.malloc(bytes);
			pixelCapacity = bytes;
		}

		// GL_BGRA == little-endian ARGB channel order for JUCE Images.
		glReadPixels(0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, pixelBuffer.getData());

		{
			const ScopedLock l(imageLock);
			pixelWidth = w;
			pixelHeight = h;
			pixelRowBytes = rowBytes;

			// Shared texture painting needs a top-down Image. Network heads
			// skip this copy and use the bottom-up BGRA buffer directly.
			if (uiRepaintEnabled)
			{
				if (!latestImage.isValid() || latestImage.getWidth() != w || latestImage.getHeight() != h)
					latestImage = Image(Image::ARGB, w, h, false);

				Image::BitmapData bd(latestImage, Image::BitmapData::writeOnly);
				for (int y = 0; y < h; ++y)
				{
					const uint8* srcRow = pixelBuffer.getData() + rowBytes * (h - 1 - y);
					memcpy(bd.getLinePointer(y), srcRow, (size_t) rowBytes);
				}
				imageGeneration.fetch_add(1, std::memory_order_release);
				publishedLayers.swapWith(currentLayers);
				publishedScene = scene;
				hasPublishedDisplayFrame = true;
			}
		}
	}

	glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void CompositionRenderer::CompositionSurface::presentLatestOnVsync()
{
	if (!uiRepaintEnabled || !isShown.load(std::memory_order_relaxed)) return;
	const juce::uint32 generation = imageGeneration.load(std::memory_order_acquire);
	if (generation == paintedGeneration) return;
	paintedGeneration = generation;
	repaint();
}

void CompositionRenderer::CompositionSurface::followDisplayLink()
{
	if (presentation == Presentation::buffered)
		stopTimer();
}

bool CompositionRenderer::isDisplayLinkPacing()
{
	return displayLinkPacing.load(std::memory_order_relaxed);
}

void CompositionRenderer::setDisplayLinkPacing(bool enabled)
{
	displayLinkPacing.store(enabled, std::memory_order_relaxed);
	if (!enabled) return;

	if (auto* timers = MPVTimers::getInstanceWithoutCreating())
		timers->enableDisplaySync();

	juce::Array<CompositionSurface::Ptr> surfaces;
	{
		const juce::ScopedLock l(surfacesLock);
		for (const auto& entry : shownSurfaces)
			if (auto surface = entry.lock())
				surfaces.add(std::move(surface));
	}
	for (const auto& surface : surfaces)
		surface->followDisplayLink();
}

void CompositionRenderer::presentOnVsync()
{
	if (!displayLinkPacing.load(std::memory_order_relaxed)) return;

	juce::Array<CompositionSurface::Ptr> surfaces;
	{
		const juce::ScopedLock l(surfacesLock);
		for (const auto& entry : shownSurfaces)
			if (auto surface = entry.lock())
				surfaces.add(std::move(surface));
	}
	for (const auto& surface : surfaces)
		surface->presentLatestOnVsync();
}

CompositionRenderer::SharedTextureOutput::SharedTextureOutput(Sequence* sequence, VideoLayer* layer) :
	sequenceFilter(sequence), layerFilter(layer)
{
}

CompositionRenderer::SharedTextureOutput::~SharedTextureOutput()
{
	if (surface != nullptr) surface->hideGL();
	if (sender != nullptr)
	{
		sender->removeSharedTextureListener(this);
		if (auto* manager = getSharedTextureManager()) manager->removeSender(sender);
		sender = nullptr;
	}
}

void CompositionRenderer::SharedTextureOutput::configure(bool enabled, const juce::String& name, int width, int height)
{
	width = juce::jlimit(16, 8192, width);
	height = juce::jlimit(16, 8192, height);
	// setEnabled waits for the sender's current draw callback to finish.
	if (!enabled && sender != nullptr) sender->setEnabled(false);

	if (enabled)
	{
		if (surface == nullptr)
		{
			surface = CompositionSurface::create(VideoGLContext::getInstance());
			surface->sequenceFilter = sequenceFilter;
			surface->layerFilter = layerFilter;
		}
		surface->setSize(width, height);
		surface->showGL();
	}
	else if (surface != nullptr)
	{
		surface->hideGL();
		surface.reset();
	}

#if JUCE_WINDOWS || JUCE_MAC
	if (enabled && sender == nullptr)
	{
		if (auto* manager = getSharedTextureManager())
		{
			sender = manager->addSender(name, width, height, true);
			sender->addSharedTextureListener(this);
		}
	}
	if (sender != nullptr)
	{
		sender->setSharingName(name);
		sender->setSize(width, height);
		if (enabled) sender->setEnabled(true);
	}
#else
	juce::ignoreUnused(name);
#endif
}

void CompositionRenderer::SharedTextureOutput::drawSharedTexture(juce::Graphics& g, juce::Rectangle<int> bounds)
{
	g.fillAll(juce::Colours::black);
	if (surface == nullptr) return;
	const juce::Image image = surface->getLatestImage();
	if (image.isValid())
		g.drawImage(image, bounds.toFloat(), juce::RectanglePlacement(juce::RectanglePlacement::stretchToFit));
}

juce::Image CompositionRenderer::CompositionSurface::getLatestImage()
{
	const ScopedLock l(imageLock);
	return latestImage;
}

bool CompositionRenderer::CompositionSurface::getLatestBGRASize(int& width, int& height, int& rowBytes)
{
	const ScopedLock l(imageLock);
	if (pixelWidth <= 0 || pixelHeight <= 0 || pixelBuffer.getData() == nullptr)
		return false;
	width = pixelWidth;
	height = pixelHeight;
	rowBytes = pixelRowBytes;
	return true;
}

bool CompositionRenderer::CompositionSurface::copyLatestBGRATo(uint8* dest, size_t destBytes, int& width, int& height, int& rowBytes)
{
	const ScopedLock l(imageLock);
	if (dest == nullptr || pixelWidth <= 0 || pixelHeight <= 0 || pixelBuffer.getData() == nullptr)
		return false;

	const size_t bytes = (size_t) pixelRowBytes * (size_t) pixelHeight;
	if (destBytes < bytes)
		return false;

	memcpy(dest, pixelBuffer.getData(), bytes);
	width = pixelWidth;
	height = pixelHeight;
	rowBytes = pixelRowBytes;
	return true;
}
