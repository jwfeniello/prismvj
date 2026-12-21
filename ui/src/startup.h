// Startup rules (the Electron app's startup.test.mjs and startup.cjs): test and
// debugging launches stay hidden and never block on a dialog; logs go under
// the profile (or PRISM_TEST_DATA).
#pragma once

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace prism::ui {

// PRISM_HEADLESS=1, PRISM_TEST_DATA, NODE_TEST_CONTEXT, CI (not 0/false), or
// --headless / --inspect* / --remote-debugging-* on the command line.
bool isAutomatedLaunch(const QProcessEnvironment& env, const QStringList& arguments);

// PRISM_TEST_DATA when set, else the user's application data folder.
// PRISM_TEST_DATA (an automated launch), else PRISM_PROFILE (--profile), else
// the per-user application data folder.
QString profileDirectory(const QProcessEnvironment& env);

// Sends Qt's messages (and the engine's stderr, see EngineConnection) to
// <profile>/logs/prism-ui.log as well as stderr. Returns the log path.
QString installLog(const QString& profile);

}  // namespace prism::ui
