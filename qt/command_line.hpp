#ifndef EDITROOM_QT_COMMAND_LINE_HPP
#define EDITROOM_QT_COMMAND_LINE_HPP

#include <optional>

std::optional<int> runEditroomCommand(int argc, char **argv);
void configureGuiDiagnostics();

#endif
