#pragma once

// Both modes use OpenGL.
enum class RenderBackendKind {
    OpenGLCompatibility,
    OpenGLPipelined,
};

inline const char* renderBackendName(RenderBackendKind backend) {
    switch (backend) {
        case RenderBackendKind::OpenGLPipelined: return "Pipelined OpenGL";
        case RenderBackendKind::OpenGLCompatibility:
        default: return "Compatibility OpenGL";
    }
}

inline bool renderBackendUsesPbo(RenderBackendKind backend) {
    return backend == RenderBackendKind::OpenGLPipelined;
}
