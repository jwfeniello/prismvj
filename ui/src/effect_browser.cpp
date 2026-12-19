#include "effect_browser.h"

#include <QDialogButtonBox>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QHeaderView>
#include <QPushButton>
#include <QVBoxLayout>

#include <map>

#include "isf_library.h"
#include "isf_library_dialog.h"
#include "logic/registry.h"

namespace prism::ui {

namespace {
QString text(const prism::json::Value* v) { return v && v->isString() ? QString::fromStdString(v->asString()) : QString(); }
constexpr int kTypeRole = Qt::UserRole + 1;
}  // namespace

EffectBrowser::EffectBrowser(QWidget* parent, logic::Registry::Kind kind) : QDialog(parent) {
  const bool sources = kind == logic::Registry::Kind::Source, audio = kind == logic::Registry::Kind::AudioEffect;
  setObjectName(sources ? QStringLiteral("sourceBrowser") : QStringLiteral("effectBrowser"));
  setWindowTitle(sources ? tr("Add source") : audio ? tr("Add audio effect") : tr("Add effect"));
  resize(420, 520);
  auto* layout = new QVBoxLayout(this);
  search_ = new QLineEdit(this);
  search_->setObjectName(QStringLiteral("effectSearch"));
  search_->setPlaceholderText(sources ? tr("Search sources") : tr("Search effects"));
  search_->setClearButtonEnabled(true);
  tree_ = new QTreeWidget(this);
  tree_->setObjectName(QStringLiteral("effectTree"));
  tree_->setHeaderHidden(true);
  layout->addWidget(search_);
  layout->addWidget(tree_, 1);
  // Import from disk: ISF .fs files (with a matching .vs and imported images), or a folder.
  auto* isfRow = new QHBoxLayout;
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

  kind_ = kind;
  populate();

  auto choose = [this] {
    const QTreeWidgetItem* item = tree_->currentItem();
    if (!item || item->data(0, kTypeRole).toString().isEmpty()) return;
    chosen_ = item->data(0, kTypeRole).toString();
    accept();
  };
  connect(add, &QPushButton::clicked, this, choose);
  connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
  connect(tree_, &QTreeWidget::itemDoubleClicked, this, choose);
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
  for (int g = 0; g < tree_->topLevelItemCount(); ++g)
    for (int i = 0; i < tree_->topLevelItem(g)->childCount(); ++i) count += tree_->topLevelItem(g)->child(i)->isHidden() || tree_->topLevelItem(g)->isHidden() ? 0 : 1;
  return count;
}

}  // namespace prism::ui
