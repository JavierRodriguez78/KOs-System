#pragma once
#include "diagnostic_io.h"

static inline const char* file_error(int32_t status) {
    return status == KOS_SC_E_ACCESS ? "access denied: " :
           status == KOS_SC_E_NOT_FOUND ? "not found: " :
           status == KOS_SC_E_EXISTS ? "already exists: " :
           status == KOS_SC_E_IS_DIR ? "is a directory: " :
           status == KOS_SC_E_TOO_LONG ? "path too long: " :
           status == KOS_SC_E_ARGUMENT ? "invalid path or request: " :
           status == KOS_SC_E_UNSUPPORTED ? "filesystem unsupported: " : "I/O failed: ";
}

static inline int file_problem(const char* tool, const char* path, int32_t status) {
    emit(tool); emit(": "); emit(file_error(status)); emit(path); emit("\n");
    return 1;
}
