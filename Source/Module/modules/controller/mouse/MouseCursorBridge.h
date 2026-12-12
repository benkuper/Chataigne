/*
  ==============================================================================

    MouseCursorBridge.h
    macOS NSCursor system cursor context detection bridge

  ==============================================================================
*/

#pragma once

#include <string>

namespace mousemac
{
    struct CursorContextInfo
    {
        std::string name;
        std::string raw;
    };

    CursorContextInfo detectCursorContext();
}
