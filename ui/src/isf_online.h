// The ISF community library at editor.isf.video (milestone 3B), the port of
// the Electron app's isf-online.cjs: search results and shaders from its public JSON
// API, thumbnails and bundled images from its Cloudinary account. Installed
// shaders are saved under <profile>/ISF Library/<id>/ (shader.fs, shader.vs,
// images, meta.json) and registered again at start. Responses are untrusted:
// every id, size and value is checked. PRISM_ISF_API and PRISM_ISF_IMAGES
// replace the two hosts (tests run against a local server).
#pragma once

#include <QByteArray>
#include <QHash>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <QStringList>

#include <functional>
#include <optional>
#include <vector>

#include "protocol/json.h"

namespace prism::ui {

class IsfOnline : public QObject {
  Q_OBJECT
 public:
  static constexpr int kPageSize = 18;
  static const QStringList& categories();
  // popular, newest, oldest, title, relevance -> the API's sort names.
  static QString sortName(const QString& sort);
  // shaderKind(): transition, effect or source from the JSON header.
  static QString shaderKind(const QByteArray& fragment);

  explicit IsfOnline(const QString& libraryDir, QObject* parent = nullptr);

  struct Item {
    QString id, title, author, description, kind, created, link;
    QStringList categories;
    int stars = 0;
    QString cloud;  // thumbnail id on Cloudinary, or ""
  };
  struct Page {
    std::vector<Item> items;
    int total = 0, page = 0;
    bool more = false;
  };
  using SearchDone = std::function<void(const Page&, const QString& error)>;
  void search(const QString& query, const QString& category, const QString& sort, int page, SearchDone done);
  // A thumbnail (cached); empty when there is none or it failed.
  void thumbnail(const QString& cloudId, std::function<void(const QByteArray&)> done);

  // An installed shader, as IsfLibrary imports it.
  struct Entry {
    QString id, name, author, link, description, kind;
    std::string text, vertex;
    json::Value assets;  // name -> data: URL
  };
  using InstallDone = std::function<void(const std::optional<Entry>&, const QString& error)>;
  void install(const QString& id, InstallDone done);
  std::vector<Entry> library() const;
  bool remove(const QString& id);
  QString libraryDir() const { return libraryDir_; }

 private:
  using Got = std::function<void(const QByteArray& body, const QString& type, const QString& error)>;
  void get(const QString& url, qint64 maxBytes, Got done);
  std::optional<Entry> entry(const QString& id) const;
  void remember(const json::Value& item);

  static QString api();
  static QString images();
  QString libraryDir_, site_;
  QNetworkAccessManager network_;
  QHash<QString, json::Value> sources_;  // search results, for installing when the shader request fails
  QHash<QString, QByteArray> thumbnails_;
};

}  // namespace prism::ui
