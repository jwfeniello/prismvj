// Imported ISF shaders (milestone 3B, the ISF browser's "Import from disk"):
// .fs files, or folders read one level deep as reference/node/isf-library.cjs
// does, translated by logic::isf::parse (the port of reference/fx/isf.js) and
// registered as effects, generators or transitions. The paths are kept in
// the settings and imported again at startup; MainWindow sends the entries
// to the engine with fx.define.
#pragma once

#include <QObject>
#include <QStringList>

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>
#include <string>

#include "isf_online.h"
#include "protocol/json.h"

namespace prism::ui {

class IsfLibrary : public QObject {
  Q_OBJECT
 public:
  static IsfLibrary& instance();

  struct Result {
    QString path, id, kind, error;
    QStringList warnings;
  };
  // Imports files and folders, remembers them, and announces the change.
  std::vector<Result> import(const QStringList& paths);
  // Imports what the settings remember (at startup).
  std::vector<Result> restore();
  // The online library (editor.isf.video), installing under <profile>/ISF Library.
  IsfOnline& online();
  // Installs a shader from the online library and registers it as isf:web-<id>.
  void installOnline(const QString& id, std::function<void(const Result&)> done);
  // The online id of an installed shader's definition id, or "".
  static QString onlineId(const QString& definitionId);
  // Forgets an imported shader (an online one is uninstalled) (and the file or folder it came from, when
  // nothing else from there is left).
  void remove(const QString& id);
  bool imported(const QString& id) const { return entries_.count(id.toStdString()) > 0; }
  // fx.define bodies for everything imported (sent after each engine start).
  json::Value defineBody() const;

  // One .fs file: { name, path, text, vertex, assets } as scanISFFolder gives it.
  struct File {
    QString name, path;
    std::string text, vertex;
    json::Value assets;
  };
  static std::optional<File> readFile(const QString& path);
  // scanISFFolder(): .fs files in the folder and its direct subfolders.
  static std::vector<File> scanFolder(const QString& folder, int maxFiles = 500);

 signals:
  // Entries to define (catalog entries) and ids to remove.
  void changed(const json::Value& defined, const QStringList& removed);

 private:
  IsfLibrary() = default;
  Result add(const File& file, json::Array& defined, const IsfOnline::Entry* online = nullptr);
  std::unique_ptr<IsfOnline> online_;
  void save() const;

  struct Entry {
    QString source;  // the file or folder it was imported from
    json::Value catalogEntry;
    int kind = 0;  // logic::Registry::Kind
  };
  std::map<std::string, Entry> entries_;
  QStringList sources_;
};

}  // namespace prism::ui
