#include "isf_online.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QDateTime>
#include <QNetworkReply>
#include <QPointer>
#include <QRegularExpression>
#include <QUrlQuery>

#include <memory>

#include "protocol/base64.h"

namespace prism::ui {

namespace {
using json::Array;
using json::Object;
using json::Value;

constexpr qint64 kMaxSource = 512 * 1024, kMaxImage = 4 * 1024 * 1024, kMaxJson = 8 * 1024 * 1024;
constexpr int kMaxImages = 8;
const QRegularExpression kId(QStringLiteral("^[a-f0-9]{24}$"));
const QRegularExpression kCloudId(QStringLiteral("^[A-Za-z0-9_-]{1,120}$"));
const QRegularExpression kImageName(QStringLiteral("^[A-Za-z_][A-Za-z0-9_]{0,63}$"));
const std::map<QString, QString>& imageTypes() {
  static const std::map<QString, QString> types{{"image/png", "png"}, {"image/jpeg", "jpg"}, {"image/gif", "gif"}, {"image/webp", "webp"}, {"image/bmp", "bmp"}};
  return types;
}

bool isId(const QString& value) { return kId.match(value).hasMatch(); }
const Value* field(const Value* value, std::string_view key) { return value && value->isObject() ? value->find(key) : nullptr; }
// text(value, max): a string cut to max UTF-16 units, or "".
QString text(const Value* value, int max) { return value && value->isString() ? QString::fromStdString(value->asString()).left(max) : QString(); }
QString itemId(const Value& item) {
  const QString id = text(field(&item, "id"), 64);
  return id.isEmpty() ? text(field(&item, "_id"), 64) : id;
}
QString dataUrl(const QString& type, const QByteArray& body) {
  return QStringLiteral("data:%1;base64,").arg(type) + QString::fromLatin1(body.toBase64());
}
}  // namespace

// The hosts, read per request so a test can point them at a local server.
QString IsfOnline::api() { return qEnvironmentVariable("PRISM_ISF_API", QStringLiteral("https://editor.isf.video/api")); }
QString IsfOnline::images() { return qEnvironmentVariable("PRISM_ISF_IMAGES", QStringLiteral("https://res.cloudinary.com/hrlz5rsqo/image/upload")); }

const QStringList& IsfOnline::categories() {
  static const QStringList list{"Generator", "Color Adjustment", "Color Effect", "Blur", "Distortion Effect", "Glitch", "Halftone Effect",
                                "Masking", "Patterns", "Sharpen", "Stylize", "Tile Effect", "Geometry Adjustment", "Film", "Transition", "Examples"};
  return list;
}

QString IsfOnline::sortName(const QString& sort) {
  static const std::map<QString, QString> sorts{{"popular", QStringLiteral("Popularity \u2193")}, {"newest", QStringLiteral("Date Created \u2193")},
                                                {"oldest", QStringLiteral("Date Created \u2191")}, {"title", QStringLiteral("Title \u2191")}, {"relevance", QStringLiteral("Relevance")}};
  const auto found = sorts.find(sort);
  return found != sorts.end() ? found->second : sorts.at(QStringLiteral("popular"));
}

QString IsfOnline::shaderKind(const QByteArray& fragment) {
  static const QRegularExpression headerPattern(QStringLiteral("^\\s*/\\*([\\s\\S]*?)\\*/"));
  const QString header = headerPattern.match(QString::fromUtf8(fragment)).captured(1);
  const auto named = [&](const char* name) { return QRegularExpression(QStringLiteral("\"NAME\"\\s*:\\s*\"%1\"").arg(QLatin1String(name))).match(header).hasMatch(); };
  if (named("startImage") && named("endImage")) return QStringLiteral("transition");
  return named("inputImage") ? QStringLiteral("effect") : QStringLiteral("source");
}

IsfOnline::IsfOnline(const QString& libraryDir, QObject* parent)
    : QObject(parent),
      libraryDir_(libraryDir),
      site_(QStringLiteral("https://editor.isf.video/shaders")) {}

// _get(): no redirects, a timeout, and a size limit enforced while reading.
void IsfOnline::get(const QString& url, qint64 maxBytes, Got done) {
  QNetworkRequest request{QUrl(url)};
  request.setRawHeader("Accept", "application/json, image/*");
  request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
  request.setTransferTimeout(20000);
  QNetworkReply* reply = network_.get(request);
  auto tooLarge = std::make_shared<bool>(false);
  connect(reply, &QNetworkReply::metaDataChanged, reply, [reply, maxBytes, tooLarge] {
    bool known = false;
    const qint64 length = reply->header(QNetworkRequest::ContentLengthHeader).toLongLong(&known);
    if (known && length > maxBytes) { *tooLarge = true; reply->abort(); }
  });
  connect(reply, &QNetworkReply::downloadProgress, reply, [reply, maxBytes, tooLarge](qint64 received) {
    if (received > maxBytes) { *tooLarge = true; reply->abort(); }
  });
  connect(reply, &QNetworkReply::finished, this, [reply, maxBytes, tooLarge, done = std::move(done)] {
    reply->deleteLater();
    const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (*tooLarge) return done({}, {}, tr("The ISF library sent too much data."));
    if (status == 404) return done({}, {}, tr("That shader is no longer on editor.isf.video."));
    if (status >= 300 || (status == 0 && reply->error() != QNetworkReply::NoError))
      return done({}, {}, status ? tr("editor.isf.video answered %1.").arg(status) : tr("Could not reach editor.isf.video: %1").arg(reply->errorString()));
    const QByteArray body = reply->readAll();
    if (body.size() > maxBytes) return done({}, {}, tr("The ISF library sent too much data."));
    const QString type = reply->header(QNetworkRequest::ContentTypeHeader).toString().section(QLatin1Char(';'), 0, 0).trimmed().toLower();
    done(body, type, {});
  });
}

void IsfOnline::remember(const Value& item) {
  const QString id = itemId(item);
  const Value* fragment = field(&item, "rawFragmentSource");
  if (!isId(id) || !fragment || !fragment->isString() || fragment->asString().empty() || static_cast<qint64>(fragment->asString().size()) > kMaxSource) return;
  if (sources_.size() >= 300 && !sources_.contains(id)) sources_.erase(sources_.begin());
  sources_.insert(id, item);
}

void IsfOnline::search(const QString& query, const QString& category, const QString& sort, int page, SearchDone done) {
  const int from = std::min(9982, std::max(0, page) * kPageSize);
  QUrlQuery params;
  params.addQueryItem(QStringLiteral("q"), query.left(100).trimmed());
  params.addQueryItem(QStringLiteral("sort"), sortName(sort));
  params.addQueryItem(QStringLiteral("from"), QString::number(from));
  params.addQueryItem(QStringLiteral("showPrivate"), QStringLiteral("false"));
  if (categories().contains(category)) params.addQueryItem(QStringLiteral("category"), category);
  get(api() + QStringLiteral("/search?") + params.toString(QUrl::FullyEncoded), kMaxJson, [this, from, done](const QByteArray& body, const QString&, const QString& error) {
    if (!error.isEmpty()) return done({}, error);
    Value json;
    try { json = json::parse(body.toStdString()); } catch (...) { return done({}, tr("editor.isf.video sent an unreadable answer.")); }
    Page result;
    const Value* shaders = field(&json, "shaders");
    if (shaders && shaders->isArray()) {
      int seen = 0;
      for (const Value& item : shaders->asArray()) {
        if (seen++ >= kPageSize) break;
        const QString id = itemId(item);
        if (!item.isObject() || !isId(id)) continue;
        remember(item);
        Item out;
        out.id = id;
        out.title = text(field(&item, "title"), 80).trimmed();
        if (out.title.isEmpty()) out.title = QStringLiteral("Untitled");
        out.author = text(field(&item, "username"), 60);
        if (out.author.isEmpty()) out.author = text(field(field(&item, "user"), "username"), 60);
        out.description = text(field(&item, "description"), 300);
        if (const Value* list = field(&item, "publicCategories"); list && list->isArray())
          for (const Value& value : list->asArray())
            if (value.isString() && out.categories.size() < 4) out.categories << QString::fromStdString(value.asString()).left(40);
        if (const Value* stars = field(&item, "stars"); stars && stars->isArray()) out.stars = static_cast<int>(stars->asArray().size());
        const Value* fragment = field(&item, "rawFragmentSource");
        out.kind = shaderKind(fragment && fragment->isString() ? QByteArray::fromStdString(fragment->asString()) : QByteArray());
        out.created = text(field(&item, "createdAt"), 40);
        out.link = site_ + QLatin1Char('/') + id;
        const QString cloud = text(field(&item, "thumbnailCloudinaryId"), 200);
        if (kCloudId.match(cloud).hasMatch()) out.cloud = cloud;
        result.items.push_back(out);
      }
    }
    const Value* total = field(&json, "numberOfResults");
    result.total = total && total->isNumber() && std::isfinite(total->asNumber()) ? std::max(0, static_cast<int>(total->asNumber())) : static_cast<int>(result.items.size());
    result.page = from / kPageSize;
    result.more = from + kPageSize < std::min(result.total, 10000);
    done(result, {});
  });
}

void IsfOnline::thumbnail(const QString& cloudId, std::function<void(const QByteArray&)> done) {
  if (!kCloudId.match(cloudId).hasMatch()) return done({});
  if (thumbnails_.contains(cloudId)) return done(thumbnails_.value(cloudId));
  get(images() + QStringLiteral("/c_fill,h_126,w_180/%1.jpg").arg(cloudId), kMaxImage, [this, cloudId, done](const QByteArray& body, const QString& type, const QString& error) {
    const QByteArray image = error.isEmpty() && imageTypes().count(type) ? body : QByteArray();
    if (thumbnails_.size() > 400) thumbnails_.erase(thumbnails_.begin());
    thumbnails_.insert(cloudId, image);
    done(image);
  });
}

void IsfOnline::install(const QString& id, InstallDone done) {
  if (!isId(id)) return done(std::nullopt, tr("Invalid shader id."));
  get(api() + QStringLiteral("/shaders/") + id, kMaxJson, [this, id, done](const QByteArray& body, const QString&, const QString& error) {
    Value item;
    if (error.isEmpty()) {
      try { item = json::parse(body.toStdString()); } catch (...) { return done(std::nullopt, tr("editor.isf.video sent an unreadable answer.")); }
    } else if (sources_.contains(id)) {
      item = sources_.value(id);
    } else {
      return done(std::nullopt, error);
    }
    const Value* fragmentValue = field(&item, "rawFragmentSource");
    const Value* vertexValue = field(&item, "rawVertexSource");
    const std::string fragment = fragmentValue && fragmentValue->isString() ? fragmentValue->asString() : "";
    const std::string vertex = vertexValue && vertexValue->isString() ? vertexValue->asString() : "";
    if (fragment.empty() || static_cast<qint64>(fragment.size()) > kMaxSource || static_cast<qint64>(vertex.size()) > kMaxSource ||
        fragment.find('\0') != std::string::npos || vertex.find('\0') != std::string::npos)
      return done(std::nullopt, tr("That shader has no usable source."));
    const QString folder = QDir(libraryDir_).filePath(id);
    QDir(folder).removeRecursively();
    if (!QDir().mkpath(folder)) return done(std::nullopt, tr("Cannot write the ISF library folder."));
    // Bundled images, one after another; a missing one reads as black.
    struct Job {
      QString id, folder;
      Value item;
      std::string fragment, vertex;
      std::vector<std::pair<QString, QString>> pending;  // name, cloud id
      Object images;
      InstallDone done;
    };
    auto job = std::make_shared<Job>(Job{id, folder, item, fragment, vertex, {}, {}, done});
    if (const Value* images = field(&item, "images"); images && images->isArray())
      for (const Value& image : images->asArray()) {
        if (static_cast<int>(job->pending.size()) >= kMaxImages) break;
        const QString name = text(field(&image, "name"), 64), cloud = text(field(&image, "cloudinaryId"), 200);
        if (kImageName.match(name).hasMatch() && kCloudId.match(cloud).hasMatch()) job->pending.push_back({name, cloud});
      }
    auto finish = [this, job] {
      const Value& item = job->item;
      QString title = text(field(&item, "title"), 80).trimmed();
      QString author = text(field(field(&item, "user"), "username"), 60);
      if (author.isEmpty()) author = text(field(&item, "username"), 60);
      const Object meta{{"id", job->id.toStdString()}, {"title", (title.isEmpty() ? QStringLiteral("Untitled") : title).toStdString()}, {"author", author.toStdString()},
                        {"description", text(field(&item, "description"), 300).toStdString()}, {"link", (site_ + QLatin1Char('/') + job->id).toStdString()},
                        {"kind", shaderKind(QByteArray::fromStdString(job->fragment)).toStdString()}, {"images", job->images},
                        {"installed", QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs).toStdString()}};
      const auto write = [&](const QString& name, const QByteArray& bytes) {
        QFile file(QDir(job->folder).filePath(name));
        return file.open(QIODevice::WriteOnly) && file.write(bytes) == bytes.size();
      };
      bool ok = write(QStringLiteral("shader.fs"), QByteArray::fromStdString(job->fragment));
      if (QString::fromStdString(job->vertex).trimmed().size()) ok = ok && write(QStringLiteral("shader.vs"), QByteArray::fromStdString(job->vertex));
      ok = ok && write(QStringLiteral("meta.json"), QByteArray::fromStdString(json::serialize(Value(meta))));
      if (!ok) return job->done(std::nullopt, tr("Cannot write the ISF library folder."));
      job->done(entry(job->id), {});
    };
    auto next = std::make_shared<std::function<void()>>();
    *next = [this, job, finish, next] {
      if (job->pending.empty()) { finish(); *next = nullptr; return; }
      const auto [name, cloud] = job->pending.front();
      job->pending.erase(job->pending.begin());
      get(images() + QLatin1Char('/') + cloud, kMaxImage, [job, name, next](const QByteArray& body, const QString& type, const QString& error) {
        const auto extension = imageTypes().find(type);
        if (error.isEmpty() && extension != imageTypes().end()) {
          const QString file = name + QLatin1Char('.') + extension->second;
          QFile out(QDir(job->folder).filePath(file));
          if (out.open(QIODevice::WriteOnly) && out.write(body) == body.size()) job->images[name.toStdString()] = file.toStdString();
        }
        (*next)();
      });
    };
    (*next)();
  });
}

std::optional<IsfOnline::Entry> IsfOnline::entry(const QString& id) const {
  const QDir folder(QDir(libraryDir_).filePath(id));
  QFile metaFile(folder.filePath(QStringLiteral("meta.json")));
  QFile shader(folder.filePath(QStringLiteral("shader.fs")));
  if (!metaFile.open(QIODevice::ReadOnly) || !shader.open(QIODevice::ReadOnly)) return std::nullopt;
  Value meta;
  try { meta = json::parse(metaFile.read(1024 * 1024).toStdString()); } catch (...) { return std::nullopt; }
  const QByteArray fragment = shader.read(kMaxSource + 1);
  if (fragment.size() > kMaxSource) return std::nullopt;
  QFile vertexFile(folder.filePath(QStringLiteral("shader.vs")));
  const QByteArray vertex = vertexFile.open(QIODevice::ReadOnly) ? vertexFile.read(kMaxSource) : QByteArray();
  Object assets;
  if (const Value* images = field(&meta, "images"); images && images->isObject()) {
    int count = 0;
    for (const auto& [name, file] : images->asObject()) {
      if (count++ >= kMaxImages || !file.isString()) continue;
      const QString fileName = QString::fromStdString(file.asString());
      const QString extension = QFileInfo(fileName).suffix().toLower();
      QString type;
      for (const auto& [mime, ext] : imageTypes()) if (ext == extension) type = mime;
      if (type.isEmpty() || QFileInfo(fileName).fileName() != fileName) continue;
      QFile image(folder.filePath(fileName));
      if (!image.open(QIODevice::ReadOnly) || image.size() > kMaxImage) continue;
      assets[name] = dataUrl(type, image.readAll()).toStdString();
    }
  }
  Entry out;
  out.id = id;
  out.name = text(field(&meta, "title"), 80);
  if (out.name.isEmpty()) out.name = QStringLiteral("Untitled");
  out.author = text(field(&meta, "author"), 60);
  out.link = site_ + QLatin1Char('/') + id;
  out.description = text(field(&meta, "description"), 300);
  out.kind = shaderKind(fragment);
  out.text = fragment.toStdString();
  out.vertex = vertex.toStdString();
  out.assets = assets;
  return out;
}

std::vector<IsfOnline::Entry> IsfOnline::library() const {
  std::vector<Entry> result;
  const QStringList folders = QDir(libraryDir_).entryList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
  for (int i = 0; i < folders.size() && i < 2000; ++i)
    if (isId(folders[i]))
      if (auto found = entry(folders[i])) result.push_back(std::move(*found));
  return result;
}

bool IsfOnline::remove(const QString& id) {
  if (!isId(id)) return false;
  return QDir(QDir(libraryDir_).filePath(id)).removeRecursively();
}

}  // namespace prism::ui
