#include "files_panel.h"

#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QPushButton>
#include <QStandardPaths>
#include <QVBoxLayout>

#include "preferences.h"

namespace prism::ui {

namespace {
const QStringList kImages{QStringLiteral("png"), QStringLiteral("jpg"), QStringLiteral("jpeg"), QStringLiteral("webp"), QStringLiteral("bmp"), QStringLiteral("gif"),
                          QStringLiteral("tif"), QStringLiteral("tiff")};
const QStringList kMovies{QStringLiteral("mov"), QStringLiteral("mp4"), QStringLiteral("m4v"), QStringLiteral("webm"), QStringLiteral("mkv"), QStringLiteral("avi")};
const QStringList kSounds{QStringLiteral("wav"), QStringLiteral("mp3"), QStringLiteral("flac"), QStringLiteral("m4a"), QStringLiteral("aac"), QStringLiteral("aiff"),
                          QStringLiteral("aif"), QStringLiteral("ogg"), QStringLiteral("oga")};
}  // namespace

QString FilesPanel::kindOf(const QString& path) {
  const QString suffix = QFileInfo(path).suffix().toLower();
  if (kImages.contains(suffix)) return QStringLiteral("image");
  if (kMovies.contains(suffix)) return QStringLiteral("video");
  if (kSounds.contains(suffix)) return QStringLiteral("audio");
  return {};
}

FilesPanel::FilesPanel(QWidget* parent) : QWidget(parent) {
  setObjectName(QStringLiteral("filesPanel"));
  auto* layout = new QVBoxLayout(this);
  auto* row = new QHBoxLayout();
  path_ = new QLineEdit(this);
  path_->setObjectName(QStringLiteral("filesFolder"));
  auto* browse = new QPushButton(tr("Folder…"), this);
  row->addWidget(path_, 1);
  row->addWidget(browse);
  layout->addLayout(row);
  model_ = new QFileSystemModel(this);
  model_->setFilter(QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot);
  QStringList filters;
  for (const QString& suffix : kImages + kMovies) filters << QStringLiteral("*.") + suffix;
  model_->setNameFilters(filters);
  model_->setNameFilterDisables(false);  // hide other files instead of greying them
  view_ = new QTreeView(this);
  view_->setObjectName(QStringLiteral("filesView"));
  view_->setModel(model_);
  view_->setColumnHidden(2, true);  // type
  view_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
  layout->addWidget(view_, 1);
  auto* add = new QPushButton(tr("Add to layer"), this);
  add->setObjectName(QStringLiteral("filesAdd"));
  layout->addWidget(add);

  connect(view_, &QTreeView::doubleClicked, this, &FilesPanel::choose);
  connect(add, &QPushButton::clicked, this, [this] { choose(view_->currentIndex()); });
  connect(path_, &QLineEdit::editingFinished, this, [this] { setFolder(path_->text()); });
  connect(browse, &QPushButton::clicked, this, [this] {
    QFileDialog::Options options = QFileDialog::ShowDirsOnly;
    if (!nativeDialogsAllowed()) options |= QFileDialog::DontUseNativeDialog;
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Media folder"), this->folder(), options);
    if (!folder.isEmpty()) setFolder(folder);
  });
  setFolder(QStandardPaths::writableLocation(QStandardPaths::MoviesLocation));
}

void FilesPanel::setFolder(const QString& folder) {
  path_->setText(QDir::toNativeSeparators(folder));
  view_->setRootIndex(model_->setRootPath(folder));
}

QString FilesPanel::folder() const { return model_->rootPath(); }

void FilesPanel::choose(const QModelIndex& index) {
  if (!index.isValid() || model_->isDir(index)) return;
  const QString path = model_->filePath(index);
  if (!kindOf(path).isEmpty()) emit fileChosen(path);
}

}  // namespace prism::ui
