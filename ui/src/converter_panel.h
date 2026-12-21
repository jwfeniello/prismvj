// The HAP converter (milestone 3B), the Qt counterpart of the Electron
// converter window: files are probed with ffprobe, checked for real
// transparency, and encoded to HAP / HAP Alpha / HAP Q by ffmpeg, two at a
// time, with progress. Arguments come from engine/src/logic/hap_convert.cpp,
// the port of reference/node/hap-converter.cjs.
#pragma once

#include <QImage>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <QWidget>

#include <optional>
#include <vector>

#include "media/image_sequence.h"
#include "protocol/json.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QSlider;
class QSpinBox;
class QTreeWidget;
class QTreeWidgetItem;
class QPushButton;
class QLabel;

namespace prism::ui {

class InOutBar;

class ConverterPanel : public QWidget {
  Q_OBJECT
 public:
  explicit ConverterPanel(QWidget* parent = nullptr);
  ~ConverterPanel() override;

  // ffmpeg / ffprobe, found as the Electron app finds them; empty if missing.
  static QString findTool(const QString& name);

  // Movies, folders (searched three levels deep) and image sequences: one
  // numbered still stands for its whole run.
  void addFiles(const QStringList& paths);
  // Converts only from `start` to `end` seconds of an item (end 0: its end).
  void setTrim(std::size_t index, double start, double end);
  // Shows an item's picture at `seconds` (the list and the slider call this).
  void preview(std::size_t index, double seconds);
  const QImage& previewImage() const { return previewImage_; }
  void convert();
  void cancel();
  // The raw settings the controls describe (normalized before use).
  json::Value settings() const;
  void setSettings(const json::Value& raw);

  enum class Status { Probing, Ready, Queued, Running, Done, Failed, Cancelled };
  struct Item {
    QString path, output, error;
    json::Value info;  // hap::probeItem(), alpha upgraded to "used" when a frame is transparent
    Status status = Status::Probing;
    double progress = 0;
    QPointer<QProcess> process;
    QTreeWidgetItem* row = nullptr;
    std::optional<media::ImageSequence> sequence;  // then path is its first frame
    double trimStart = 0, trimEnd = 0;
    json::Value settings;
    std::string format;
  };
  const std::vector<Item>& items() const { return items_; }
  bool busy() const;

 protected:
  void dragEnterEvent(QDragEnterEvent* event) override;
  void dropEvent(QDropEvent* event) override;

 public:

 signals:
  void converted(const QString& path);
  void message(const QString& text);

 private:
  void probe(std::size_t index);
  void checkAlpha(std::size_t index);
  void pump();
  void start(std::size_t index);
  void refresh(std::size_t index);
  void chooseFolder();
  void add(const QString& path, std::optional<media::ImageSequence> sequence);
  void addFolder(const QString& folder, int depth);
  void timeSequence(Item& item);  // its length at the chosen frame rate
  QStringList inputArgs(const Item& item, double start = 0) const;
  void showSelected();
  void startPreview();
  int selected() const;
  QString freeOutput(const Item& item) const;

  std::vector<Item> items_;
  QString ffmpeg_, ffprobe_, folder_;
  QTreeWidget* list_ = nullptr;
  QComboBox *format_ = nullptr, *size_ = nullptr, *scaling_ = nullptr, *fps_ = nullptr, *output_ = nullptr;
  QSpinBox *width_ = nullptr, *height_ = nullptr;
  QPushButton *convert_ = nullptr, *cancel_ = nullptr;
  QLabel* tools_ = nullptr;
  QCheckBox* audio_ = nullptr;
  QComboBox *sampleRate_ = nullptr, *bitDepth_ = nullptr;
  QDoubleSpinBox* sequenceFps_ = nullptr;
  // The selected item: its picture, the position in it, and the part to convert.
  QWidget* previewBox_ = nullptr;
  QLabel *picture_ = nullptr, *times_ = nullptr;
  QSlider* position_ = nullptr;
  InOutBar* range_ = nullptr;
  QImage previewImage_;
  QPointer<QProcess> previewProcess_;
  int previewItem_ = -1;
  double previewAt_ = 0;
  bool previewAgain_ = false;
};

}  // namespace prism::ui
