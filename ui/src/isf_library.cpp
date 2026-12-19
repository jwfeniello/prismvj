#include "isf_library.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QProcessEnvironment>
#include <QSettings>

#include <algorithm>

#include "logic/isf_parse.h"
#include "logic/registry.h"
#include "protocol/base64.h"
#include "startup.h"

namespace prism::ui {

namespace {
using json::Array;
using json::Object;
using json::Value;
using Kind = logic::Registry::Kind;

constexpr qint64 kMaxShader = 256 * 1024, kMaxImage = 4 * 1024 * 1024;
constexpr int kMaxSubfolders = 256;

// readShader(): a regular file (not a link) under the limit, without NUL bytes.
std::optional<std::string> readShader(const QString& path) {
  const QFileInfo info(path);
  if (!info.exists() || info.isSymLink() || !info.isFile() || info.size() > kMaxShader) return std::nullopt;
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly)) return std::nullopt;
  const QByteArray bytes = file.read(kMaxShader + 1);
  if (bytes.size() > kMaxShader || bytes.contains('\0')) return std::nullopt;
  return bytes.toStdString();
}

// readAssets(): the IMPORTED images the header names, inside the shader's folder.
Value readAssets(const QString& shader, const std::string& text) {
  static const std::map<QString, QString> types{{"png", "image/png"}, {"jpg", "image/jpeg"}, {"jpeg", "image/jpeg"}, {"gif", "image/gif"}, {"webp", "image/webp"}, {"bmp", "image/bmp"}};
  Value parsed;
  try { parsed = logic::isf::parse(text, {}); } catch (...) { return nullptr; }
  const QDir folder = QFileInfo(shader).absoluteDir();
  const QString root = QDir::cleanPath(folder.absolutePath());
  Object assets;
  const Value* images = parsed.find("definition")->find("isf")->find("images");
  for (const Value& image : images->asArray()) {
    const Value* role = image.find("role");
    const Value* path = image.find("path");
    if (!role || role->asString() != "imported" || !path || !path->isString() || path->asString().empty() || assets.size() >= 8) continue;
    const QString relative = QString::fromStdString(path->asString());
    const QString full = QDir::cleanPath(folder.absoluteFilePath(relative));
    const auto type = types.find(QFileInfo(full).suffix().toLower());
    if (type == types.end() || !full.startsWith(root + QLatin1Char('/'), Qt::CaseInsensitive)) continue;
    const QFileInfo info(full);
    if (info.isSymLink() || !info.isFile() || info.size() > kMaxImage) continue;
    QFile file(full);
    if (!file.open(QIODevice::ReadOnly)) continue;
    const QByteArray bytes = file.readAll();
    assets[path->asString()] = "data:" + type->second.toStdString() + ";base64," + protocol::base64Encode(reinterpret_cast<const std::uint8_t*>(bytes.constData()), static_cast<std::size_t>(bytes.size()));
  }
  return assets;
}
}  // namespace

IsfLibrary& IsfLibrary::instance() {
  static IsfLibrary library;
  return library;
}

std::optional<IsfLibrary::File> IsfLibrary::readFile(const QString& path) {
  const std::optional<std::string> text = readShader(path);
  if (!text) return std::nullopt;
  File file;
  file.name = QFileInfo(path).fileName();
  file.path = QFileInfo(path).absoluteFilePath();
  file.text = *text;
  const QString stem = file.path.left(file.path.size() - QFileInfo(path).suffix().size() - 1);
  file.vertex = readShader(stem + QStringLiteral(".vs")).value_or(readShader(stem + QStringLiteral(".VS")).value_or(""));
  file.assets = readAssets(file.path, file.text);
  return file;
}

std::vector<IsfLibrary::File> IsfLibrary::scanFolder(const QString& folder, int maxFiles) {
  std::vector<File> results;
  const auto visit = [&](const auto& self, const QString& directory, int depth) -> void {
    QStringList subfolders;
    const QFileInfoList entries = QDir(directory).entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDir::Name);
    for (const QFileInfo& entry : entries) {
      if (static_cast<int>(results.size()) >= maxFiles) return;
      if (entry.isSymLink() || entry.fileName().startsWith(QLatin1Char('.'))) continue;
      if (entry.isDir()) {
        if (depth == 0 && subfolders.size() < kMaxSubfolders && entry.fileName() != QLatin1String("__MACOSX")) subfolders << entry.absoluteFilePath();
        continue;
      }
      if (entry.suffix().toLower() != QLatin1String("fs")) continue;
      if (auto file = readFile(entry.absoluteFilePath())) results.push_back(std::move(*file));
    }
    for (const QString& subfolder : subfolders) {
      if (static_cast<int>(results.size()) >= maxFiles) return;
      self(self, subfolder, depth + 1);
    }
  };
  visit(visit, QFileInfo(folder).absoluteFilePath(), 0);
  std::stable_sort(results.begin(), results.end(), [](const File& a, const File& b) {
    const int names = a.name.compare(b.name, Qt::CaseInsensitive);
    return names != 0 ? names < 0 : a.path < b.path;
  });
  return results;
}

IsfLibrary::Result IsfLibrary::add(const File& file, Array& defined, const IsfOnline::Entry* online) {
  Result result;
  result.path = file.path;
  try {
    logic::isf::Options options;
    options.fileName = file.name.toStdString();
    options.vertex = file.vertex;
    options.assets = file.assets;
    if (online) {
      options.id = "isf:web-" + online->id.toStdString();
      options.link = online->link.toStdString();
      options.author = online->author.toStdString();
    }
    const Value parsed = logic::isf::parse(file.text, options);
    const Value& definition = *parsed.find("definition");
    const std::string kindName = parsed.find("kind")->asString();
    const Kind kind = kindName == "transition" ? Kind::Transition : kindName == "source" ? Kind::Source : Kind::Effect;
    const std::string id = definition.find("id")->asString();
    // An earlier import with the same id is replaced, whatever kind it was.
    if (const auto old = entries_.find(id); old != entries_.end()) logic::Registry::instance().remove(static_cast<Kind>(old->second.kind), id);
    logic::Registry::instance().define(kind, definition);
    Entry entry;
    entry.source = online ? QStringLiteral("online:") + online->id : file.path;
    entry.kind = static_cast<int>(kind);
    entry.catalogEntry = logic::isf::catalogEntry(definition);
    entries_[id] = entry;
    defined.push_back(entry.catalogEntry);
    result.id = QString::fromStdString(id);
    result.kind = QString::fromStdString(kindName);
    for (const Value& warning : parsed.find("warnings")->asArray()) result.warnings << QString::fromStdString(warning.asString());
  } catch (const std::exception& problem) {
    result.error = QString::fromUtf8(problem.what());
  }
  return result;
}

std::vector<IsfLibrary::Result> IsfLibrary::import(const QStringList& paths) {
  std::vector<Result> results;
  Array defined;
  for (const QString& raw : paths) {
    const QString path = QFileInfo(raw).absoluteFilePath();
    const bool folder = QFileInfo(path).isDir();
    std::vector<File> files;
    if (folder) files = scanFolder(path);
    else if (auto file = readFile(path)) files.push_back(std::move(*file));
    else { results.push_back({path, {}, {}, tr("Cannot read %1 (missing, too large or not text).").arg(QDir::toNativeSeparators(path)), {}}); continue; }
    bool any = false;
    for (const File& file : files) {
      Result result = add(file, defined);
      if (folder && result.error.isEmpty()) entries_[result.id.toStdString()].source = path;
      any = any || result.error.isEmpty();
      results.push_back(std::move(result));
    }
    if (folder && files.empty()) results.push_back({path, {}, {}, tr("No ISF shaders (.fs) in %1.").arg(QDir::toNativeSeparators(path)), {}});
    if (any && !sources_.contains(path, Qt::CaseInsensitive)) sources_ << path;
  }
  save();
  if (!defined.empty()) emit changed(Value(Object{{"definitions", defined}}), {});
  return results;
}

std::vector<IsfLibrary::Result> IsfLibrary::restore() {
  const QStringList remembered = QSettings().value(QStringLiteral("isf/sources")).toStringList();
  sources_.clear();
  std::vector<Result> results = import(remembered);
  // Shaders installed from the online library.
  Array defined;
  for (const IsfOnline::Entry& installed : online().library()) {
    File file{installed.name, QDir(online().libraryDir()).filePath(installed.id + QStringLiteral("/shader.fs")), installed.text, installed.vertex, installed.assets};
    results.push_back(add(file, defined, &installed));
  }
  if (!defined.empty()) emit changed(Value(Object{{"definitions", defined}}), {});
  return results;
}

IsfOnline& IsfLibrary::online() {
  if (!online_) online_ = std::make_unique<IsfOnline>(QDir(profileDirectory(QProcessEnvironment::systemEnvironment())).filePath(QStringLiteral("ISF Library")));
  return *online_;
}

QString IsfLibrary::onlineId(const QString& definitionId) {
  return definitionId.startsWith(QLatin1String("isf:web-")) ? definitionId.mid(8) : QString();
}

void IsfLibrary::installOnline(const QString& id, std::function<void(const Result&)> done) {
  online().install(id, [this, done](const std::optional<IsfOnline::Entry>& installed, const QString& error) {
    if (!installed) { done({{}, {}, {}, error, {}}); return; }
    File file{installed->name, QDir(online().libraryDir()).filePath(installed->id + QStringLiteral("/shader.fs")), installed->text, installed->vertex, installed->assets};
    Array defined;
    const Result result = add(file, defined, &*installed);
    if (!defined.empty()) emit changed(Value(Object{{"definitions", defined}}), {});
    done(result);
  });
}

void IsfLibrary::remove(const QString& id) {
  const auto found = entries_.find(id.toStdString());
  if (found == entries_.end()) return;
  const QString source = found->second.source;
  if (source.startsWith(QLatin1String("online:"))) online().remove(source.mid(7));
  logic::Registry::instance().remove(static_cast<Kind>(found->second.kind), found->first);
  entries_.erase(found);
  if (std::none_of(entries_.begin(), entries_.end(), [&](const auto& entry) { return entry.second.source == source; })) sources_.removeAll(source);
  save();
  emit changed(Value(Object{{"definitions", Array{}}}), {id});
}

Value IsfLibrary::defineBody() const {
  Array definitions;
  for (const auto& [id, entry] : entries_) definitions.push_back(entry.catalogEntry);
  return Object{{"definitions", definitions}};
}

void IsfLibrary::save() const { QSettings().setValue(QStringLiteral("isf/sources"), sources_); }

}  // namespace prism::ui
