/*
  ==============================================================================

    VideoInputPlayerEngine.cpp

  ==============================================================================
*/

#include <juce_opengl/juce_opengl.h>
#include "VideoInputPlayerEngine.h"

using namespace juce;
using namespace juce::gl;

VideoInputPlayerEngine::~VideoInputPlayerEngine()
{
	if (textureId != 0 && OpenGLContext::getCurrentContext() != nullptr)
	{
		glDeleteFramebuffers(1, &readFbo);
		glDeleteTextures(1, &textureId);
	}
}

void VideoInputPlayerEngine::setModule(VideoInputModule* module)
{
	moduleRef = module != nullptr ? static_cast<ControllableContainer*>(module) : nullptr;
	const String newPath = module != nullptr ? ("module://" + module->niceName) : String();
	if (filePath != newPath)
	{
		filePath = newPath;
		loaded = filePath.isNotEmpty() && module != nullptr;
		uploadedVersion = 0;
		position = 0.0;
	}
}

VideoInputModule* VideoInputPlayerEngine::getModule() const
{
	if (moduleRef.wasObjectDeleted() || moduleRef.get() == nullptr) return nullptr;
	return dynamic_cast<VideoInputModule*>((ControllableContainer*) moduleRef.get());
}

bool VideoInputPlayerEngine::load(const juce::String& path, double startTime)
{
	position = startTime;
	if (moduleRef.wasObjectDeleted() || moduleRef.get() == nullptr) return false;
	filePath = path;
	loaded = true;
	uploadedVersion = 0;
	return true;
}

void VideoInputPlayerEngine::unload()
{
	loaded = false;
	playing = false;
}

int VideoInputPlayerEngine::getVideoWidth() const
{
	VideoInputModule* m = getModule();
	return m != nullptr ? m->videoWidth->intValue() : 0;
}

int VideoInputPlayerEngine::getVideoHeight() const
{
	VideoInputModule* m = getModule();
	return m != nullptr ? m->videoHeight->intValue() : 0;
}

void VideoInputPlayerEngine::setupGL()
{
	if (OpenGLContext::getCurrentContext() != nullptr) glReady = true;
}

void VideoInputPlayerEngine::clearGL()
{
	if (textureId != 0)
	{
		if (OpenGLContext::getCurrentContext() != nullptr)
		{
			glDeleteFramebuffers(1, &readFbo);
			glDeleteTextures(1, &textureId);
		}
		textureId = 0;
		readFbo = 0;
		texW = texH = 0;
		uploadedVersion = 0;
	}
	glReady = false;
}

void VideoInputPlayerEngine::renderGL(OpenGLFrameBuffer& target)
{
	if (!OpenGLHelpers::isContextActive()) return;
	glReady = true;

	glBindFramebuffer(GL_FRAMEBUFFER, target.getFrameBufferID());
	glViewport(0, 0, target.getWidth(), target.getHeight());
	glClearColor(0.0f, 0.0f, 0.0f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);

	VideoInputModule* m = getModule();
	if (m == nullptr) return;

	const uint64_t version = m->getFrameVersion();
	if (version == 0) return;

	float fps = 0.0f;
	uint64_t frameVersion = 0;
	int w = 0, h = 0, rowBytes = 0;
	if (!m->copyLatestFrame(staging, w, h, rowBytes, fps, frameVersion)) return;

	if (textureId == 0 || readFbo == 0 || w != texW || h != texH)
	{
		if (readFbo != 0) glDeleteFramebuffers(1, &readFbo);
		if (textureId != 0) glDeleteTextures(1, &textureId);
		textureId = 0;
		readFbo = 0;

		glGenTextures(1, &textureId);
		glBindTexture(GL_TEXTURE_2D, textureId);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_BGRA, GL_UNSIGNED_BYTE, staging.getData());
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);

		glGenFramebuffers(1, &readFbo);
		glBindFramebuffer(GL_FRAMEBUFFER, readFbo);
		glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, textureId, 0);

		texW = w;
		texH = h;
		uploadedVersion = frameVersion;
	}
	else if (frameVersion != uploadedVersion)
	{
		glBindTexture(GL_TEXTURE_2D, textureId);
		glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
		glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, GL_BGRA, GL_UNSIGNED_BYTE, staging.getData());
		glPixelStorei(GL_UNPACK_ALIGNMENT, 4);
		uploadedVersion = frameVersion;
	}

	if (texW <= 0 || texH <= 0) return;

	//Top-down source -> flipped into the layer FBO (same convention as mpv flip_y=1)
	glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.getFrameBufferID());
	glDisable(GL_SCISSOR_TEST);
	glDisable(GL_BLEND);
	glBlitFramebuffer(0, texH, texW, 0, 0, 0, target.getWidth(), target.getHeight(), GL_COLOR_BUFFER_BIT, GL_LINEAR);
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0);
}
