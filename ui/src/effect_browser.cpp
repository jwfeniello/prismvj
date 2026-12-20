#include "effect_browser.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QHeaderView>
#include <QMimeData>
#include <QPushButton>
#include <QScrollBar>
#include <QVBoxLayout>

#include <map>

#include "clip_grid.h"
#include "effect_presets.h"
#include "isf_library.h"
#include "isf_library_dialog.h"
#include "logic/registry.h"
#include "theme.h"

namespace prism::ui {

namespace {
QString text(const prism::json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
constexpr int kTypeRole = Qt::UserRole + 1, kCategoryRole = Qt::UserRole + 2, kPresetRole = Qt::UserRole + 3;

// Effects and sources can be dragged to the clip bank and the inspectors.
class CatalogTree : public QTreeWidget {
 public:
  CatalogTree(logic::Registry::Kind kind, QWidget* parent) : QTreeWidget(parent), kind_(kind) {
    setDragEnabled(true);
    setDragDropMode(QAbstractItemView::DragOnly);
  }

 protected:
  QMimeData* mimeData(const QList<QTreeWidgetItem*>& items) const override {
    const QString type = items.isEmpty() ? QString() : items.first()->data(0, kTypeRole).toString();
    if (type.isEmpty()) return nullptr;
    auto* out = new QMimeData;
    if (kind_ == logic::Registry::Kind::Source) out->setData(QLatin1String(ClipGrid::kSourceMime), type.toUtf8());
    else out->setData(QLatin1String(ClipGrid::kEffectMime), (kind_ == logic::Registry::Kind::AudioEffect ? QStringLiteral("audio:") : QStringLiteral("video:")).toUtf8() + type.toUtf8() + (items.first()->data(0, kPresetRole).toString().isEmpty() ? QByteArray() : '\n' + items.first()->data(0, kPresetRole).toString().toUtf8()));
    return out;
  }
  Qt::DropActions supportedDropActions() const override { return Qt::CopyAction; }

 private:
  logic::Registry::Kind kind_;
};
}  // namespace

EffectBrowser::EffectBrowser(QWidget* parent, logic::Registry::Kind kind, bool embedded) : QDialog(parent) {
  if (embedded) setWindowFlags(Qt::Widget);
  const bool sources = kind == logic::Registry::Kind::Source, audio = kind == logic::Registry::Kind::AudioEffect;
  setObjectName(sources ? QStringLiteral("sourceBrowser") : QStringLiteral("effectBrowser"));
  setWindowTitle(sources ? tr("Add source") : audio ? tr("Add audio effect") : tr("Add effect"));
  resize(420, 520);
  auto* layout = new QVBoxLayout(this);
  if (embedded) { layout->setContentsMargins(0, 0, 0, 0); layout->setSpacing(0); }
  // The search field on a lighter band.
  auto* band = new QWidget(this);
  band->setAutoFillBackground(true);
  QPalette shade = band->palette();
  shade.setColor(QPalette::Window, theme::kHeader);
  band->setPalette(shade);
  auto* bandLayout = new QHBoxLayout(band);
  bandLayout->setContentsMargins(14, 7, 12, 7);
  search_ = new QLineEdit(band);
  bandLayout->addWidget(search_);
  search_->addAction(theme::icon(theme::Icon::Search, theme::kAccent, theme::kAccent, 12), QLineEdit::LeadingPosition);
  search_->setObjectName(QStringLiteral("effectSearch"));
  search_->setPlaceholderText(sources ? tr("Search sources") : tr("Search effects"));
  search_->setClearButtonEnabled(true);
  tree_ = new CatalogTree(kind, this);
  tree_->setFrameShape(QFrame::NoFrame);
  tree_->setIndentation(15);
  tree_->setUniformRowHeights(true);
  tree_->setObjectName(QStringLiteral("effectTree"));
  tree_->setHeaderHidden(true);
  layout->addWidget(band);
  layout->addWidget(tree_, 1);
  // Import from disk: ISF .fs files (with a matching .vs and imported images), or a folder.
  auto* isfRow = new QHBoxLayout;
  isfRow->setContentsMargins(embedded ? 6 : 0, 4, embedded ? 6 : 0, 4);
  auto* importFiles = new QPushButton(tr("Import ISF…"), this);
  importFiles->setObjectName(QStringLiteral("importIsf"));
  auto* importFolder = new QPushButton(tr("Import folder…"), this);
  remove_ = new QPushButton(tr("Remove"), this);
  remove_->setObjectName(QStringLiteral("removeIsf"));
  remove_->setToolTip(tr("Remove the selected imported shader"));
  remove_->setEnabled(false);
  isfRow->addWidget(importFiles);
  isfRow->addWidget(importFolder);
  auto* online = new QPushButton(tr("ISF Library…"), this);
  online->setObjectName(QStringLiteral("isfOnline"));
  online->setToolTip(tr("Search and install shaders from editor.isf.video"));
  online->setVisible(!audio);
  isfRow->addWidget(online);
  isfRow->addStretch(1);
  isfRow->addWidget(remove_);
  layout->addLayout(isfRow);
  // ISF shaders are video effects and sources.
  if (audio) for (QPushButton* button : {importFiles, importFolder, remove_}) button->hide();
  status_ = new QLabel(this);
  status_->setObjectName(QStringLiteral("isfStatus"));
  status_->setWordWrap(true);
  status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
  status_->hide();
  layout->addWidget(status_);
  connect(importFiles, &QPushButton::clicked, this, [this] {
    importShaders(QFileDialog::getOpenFileNames(this, tr("Import ISF shaders"), QString(), tr("ISF shaders (*.fs);;All files (*)")));
  });
  connect(importFolder, &QPushButton::clicked, this, [this] {
    const QString folder = QFileDialog::getExistingDirectory(this, tr("Import a folder of ISF shaders"));
    if (!folder.isEmpty()) importShaders({folder});
  });
  connect(online, &QPushButton::clicked, this, [this] {
    IsfLibraryDialog library(this);
    connect(&library, &IsfLibraryDialog::installed, this, [this] { populate(); });
    library.exec();
  });
  connect(remove_, &QPushButton::clicked, this, [this] {
    const QTreeWidgetItem* item = tree_->currentItem();
    if (!item) return;
    IsfLibrary::instance().remove(item->data(0, kTypeRole).toString());
    populate();
  });
  connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem* item) {
    remove_->setEnabled(item && IsfLibrary::instance().imported(item->data(0, kTypeRole).toString()));
  });
  auto* buttons = new QDialogButtonBox(QDialogButtonBox::Cancel, this);
  QPushButton* add = buttons->addButton(tr("Add"), QDialogButtonBox::AcceptRole);
  add->setObjectName(QStringLiteral("addEffect"));
  layout->addWidget(buttons);
  if (embedded) {
    buttons->hide();
    for (QPushButton* button : {importFiles, importFolder, online, remove_, add}) button->setAutoDefault(false);
    importFolder->hide();
    connect(&IsfLibrary::instance(), &IsfLibrary::changed, this, [this] { populate(); });
    connect(&EffectPresets::instance(), &EffectPresets::changed, this, [this] { const int at = tree_->verticalScrollBar()->value(); populate(); tree_->verticalScrollBar()->setValue(at); });
  }

  kind_ = kind;
  // The panel lists effects by name alone, as they are looked for while playing.
  flat_ = embedded && kind != logic::Registry::Kind::Source;
  populate();

  auto choose = [this, embedded] {
    const QTreeWidgetItem* item = tree_->currentItem();
    if (!item || item->data(0, kTypeRole).toString().isEmpty()) return;
    chosen_ = item->data(0, kTypeRole).toString();
    if (embedded) emit picked(chosen_, item->data(0, kPresetRole).toString());
    else accept();
  };
  connect(add, &QPushButton::clicked, this, choose);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(tree_, &QTreeWidget::itemDoubleClicked, this, choose);
  connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) { if (const QString type = item->data(0, kTypeRole).toString(); !type.isEmpty()) emit looked(type, item->data(0, kPresetRole).toString()); });
  connect(search_, &QLineEdit::textChanged, this, &EffectBrowser::filter);
}

void EffectBrowser::populate() {
  tree_->clear();
  // Categories in catalog order, legacy effects left out as the Electron browser does.
  std::map<QString, QTreeWidgetItem*> categories;
  std::vector<QString> order;
  for (const auto& [id, definition] : logic::Registry::instance().definitions(kind_)) {
    (void)id;
    const prism::json::Value* legacy = definition.find("legacy");
    if (legacy && legacy->isBool() && legacy->asBool()) continue;
    const QString category = text(definition.find("category")).isEmpty() ? tr("Other") : text(definition.find("category"));
    if (flat_) {
      auto* item = new QTreeWidgetItem(tree_, QStringList{text(definition.find("name"))});
      item->setData(0, kTypeRole, text(definition.find("id")));
      item->setData(0, kCategoryRole, category);
      // Its presets under it, dimmer.
      for (const QString& name : EffectPresets::instance().names(text(definition.find("id")), kind_ == logic::Registry::Kind::AudioEffect)) {
        auto* preset = new QTreeWidgetItem(item, QStringList{name});
        preset->setData(0, kTypeRole, text(definition.find("id")));
        preset->setData(0, kPresetRole, name);
        preset->setForeground(0, theme::kMuted);
        preset->setToolTip(0, tr("A preset of %1. Double-click to add the effect with it.").arg(text(definition.find("name"))));
      }
      item->setToolTip(0, tr("%1 (%2). Double-click to add it, or drag it onto a clip, a layer or a panel.").arg(text(definition.find("name")), category));
      continue;
    }
    QTreeWidgetItem*& group = categories[category];
    if (!group) {
      group = new QTreeWidgetItem(QStringList{category});
      group->setFlags(Qt::ItemIsEnabled);
      order.push_back(category);
    }
    auto* item = new QTreeWidgetItem(group, QStringList{text(definition.find("name"))});
    item->setData(0, kTypeRole, text(definition.find("id")));
    item->setToolTip(0, text(definition.find("id")));
  }
  for (const QString& category : order) tree_->addTopLevelItem(categories[category]);
  tree_->sortItems(0, Qt::AscendingOrder);
  tree_->expandAll();
  filter(search_->text());
}

void EffectBrowser::filter(const QString& query) {
  const QString needle = query.trimmed();
  for (int g = 0; g < tree_->topLevelItemCount(); ++g) {
    QTreeWidgetItem* group = tree_->topLevelItem(g);
    if (flat_) {
      group->setHidden(!needle.isEmpty() && !group->text(0).contains(needle, Qt::CaseInsensitive) && !group->data(0, kCategoryRole).toString().contains(needle, Qt::CaseInsensitive) &&
                       !group->data(0, kTypeRole).toString().contains(needle, Qt::CaseInsensitive));
      continue;
    }
    const bool groupMatches = group->text(0).contains(needle, Qt::CaseInsensitive);
    int shown = 0;
    for (int i = 0; i < group->childCount(); ++i) {
      QTreeWidgetItem* item = group->child(i);
      const bool match = needle.isEmpty() || groupMatches || item->text(0).contains(needle, Qt::CaseInsensitive) ||
                         item->data(0, kTypeRole).toString().contains(needle, Qt::CaseInsensitive);
      item->setHidden(!match);
      shown += match ? 1 : 0;
    }
    group->setHidden(shown == 0);
  }
}

std::vector<IsfLibrary::Result> EffectBrowser::importShaders(const QStringList& paths) {
  if (paths.isEmpty()) return {};
  const std::vector<IsfLibrary::Result> results = IsfLibrary::instance().import(paths);
  populate();
  QStringList lines;
  int added = 0;
  for (const IsfLibrary::Result& result : results) {
    const QString name = QFileInfo(result.path).fileName();
    if (!result.error.isEmpty()) { lines << tr("%1: %2").arg(name, result.error); continue; }
    ++added;
    if (result.kind == QLatin1String("transition")) lines << tr("%1 is a transition: choose it as a blend mode, clip transition or crossfader blend.").arg(name);
    for (const QString& warning : result.warnings) lines << tr("%1: %2").arg(name, warning);
    // Select what was just imported, when it belongs in this browser.
    for (int g = 0; g < tree_->topLevelItemCount(); ++g)
      for (int i = 0; i < tree_->topLevelItem(g)->childCount(); ++i)
        if (tree_->topLevelItem(g)->child(i)->data(0, kTypeRole).toString() == result.id) tree_->setCurrentItem(tree_->topLevelItem(g)->child(i));
  }
  lines.prepend(tr("Imported %n shader(s).", nullptr, added));
  status_->setText(lines.join(QLatin1Char('\n')));
  status_->show();
  return results;
}

int EffectBrowser::visibleEffects() const {
  int count = 0;
  if (flat_) {
    for (int i = 0; i < tree_->topLevelItemCount(); ++i) count += tree_->topLevelItem(i)->isHidden() ? 0 : 1;
    return count;
  }
  for (int g = 0; g < tree_->topLevelItemCount(); ++g)
    for (int i = 0; i < tree_->topLevelItem(g)->childCount(); ++i) count += tree_->topLevelItem(g)->child(i)->isHidden() || tree_->topLevelItem(g)->isHidden() ? 0 : 1;
  return count;
}

}  // namespace prism::ui
