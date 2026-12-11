#include "command_line.hpp"

#include <gio/gio.h>

extern "C" {
#include "format_check.h"
#include "mcp_server.h"
#include "windows_update.h"
}

#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QStandardPaths>
#include <fcntl.h>
#include <io.h>
#include <qt_windows.h>

namespace {
bool validHandle(HANDLE handle)
{
    return handle && handle != INVALID_HANDLE_VALUE && GetFileType(handle) != FILE_TYPE_UNKNOWN;
}

void connectStdio(FILE *file, HANDLE handle, bool input)
{
    if (!validHandle(handle))
        return;
    HANDLE copy = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), handle, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS))
        return;
    const int fd = _open_osfhandle(reinterpret_cast<intptr_t>(copy),
                                  (input ? _O_RDONLY : _O_WRONLY) | _O_BINARY);
    if (fd < 0) {
        CloseHandle(copy);
        return;
    }
    if (_fileno(file) < 0)
        std::freopen("NUL", input ? "rb" : "wb", file);
    if (_fileno(file) >= 0)
        _dup2(fd, _fileno(file));
    _close(fd);
}

void prepareCommandStreams()
{
    constexpr DWORD ids[] = {STD_INPUT_HANDLE, STD_OUTPUT_HANDLE, STD_ERROR_HANDLE};
    HANDLE inherited[] = {GetStdHandle(ids[0]), GetStdHandle(ids[1]), GetStdHandle(ids[2])};
    // Pipe-based MCP clients already supply input and output. Joining a console
    // in that case can replace their streams or open a terminal unnecessarily.
    if (!validHandle(inherited[0]) || !validHandle(inherited[1]))
        AttachConsole(ATTACH_PARENT_PROCESS);
    FILE *const streams[] = {stdin, stdout, stderr};
    for (int i = 0; i < 3; ++i) {
        if (_fileno(streams[i]) < 0)
            connectStdio(streams[i], validHandle(inherited[i]) ? inherited[i] : GetStdHandle(ids[i]), i == 0);
    }
}
} // namespace
#endif

std::optional<int> runEditroomCommand(int argc, char **argv)
{
    if (argc < 2)
        return {};
    const char *command = argv[1];
    const bool bridge = std::strcmp(command, "--mcp") == 0;
    const bool formatCheck = std::strcmp(command, "--format-check") == 0;
    const bool updates = std::strcmp(command, "--check-for-updates") == 0;
    if (!bridge && !formatCheck && !updates)
        return {};
#ifdef _WIN32
    prepareCommandStreams();
#endif
    if (bridge)
        return er_mcp_bridge_for_qt(argc, argv);
    if (formatCheck)
        return er_format_check(argc - 2, argv + 2);
    return er_windows_update_cli_for_edition(argc - 2, argv + 2, ER_WINDOWS_UPDATE_QT);
}

void configureGuiDiagnostics()
{
#ifdef _WIN32
    if (validHandle(GetStdHandle(STD_ERROR_HANDLE)))
        return;
    const auto location = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    if (location.isEmpty())
        return;
    const QDir logs(QDir(location).filePath(QStringLiteral("logs")));
    if (!QDir().mkpath(logs.path()))
        return;
    const QString path = logs.filePath(QStringLiteral("editroom.log"));
    if (QFileInfo(path).size() > 2 * 1024 * 1024) {
        QFile::remove(path + QStringLiteral(".previous"));
        QFile::rename(path, path + QStringLiteral(".previous"));
    }
    if (_wfreopen(reinterpret_cast<const wchar_t *>(path.utf16()), L"ab", stderr)) {
        std::setvbuf(stderr, nullptr, _IONBF, 0);
        qputenv("QT_FORCE_STDERR_LOGGING", "1");
    }
#endif
}
