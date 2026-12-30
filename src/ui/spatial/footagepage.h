#pragma once

#include "ui/spatial/depthmodels.h"
#include "ui/spatial/spatialeditor.h"
#include "ui/spatial/spatialtask.h"

#include <QWidget>

class QComboBox;
class QFormLayout;
class QLabel;
class QProgressBar;
class QPushButton;
class SpatialViewport;

// everything that is worked out from the footage: depth, surfaces, the camera
class FootagePage : public QWidget {
    Q_OBJECT
public:
    FootagePage(SpatialEditor* editor, SpatialViewport* view, QWidget* parent = nullptr);
    ~FootagePage() override;
    SpatialTask* task() const { return job; }
    DepthModels* models() const { return depthModels; }

    void makeDepth(bool single);
    // names the maps these settings produce
    static QString flavour(const Spatial::DepthSettings& depth);

private:
    SpatialEditor* editor;
    SpatialViewport* view;
    SpatialTask* job;
    DepthModels* depthModels;
    QFormLayout* form;
    QLabel* status;
    QProgressBar* bar;
    QPushButton* stopButton;
    QComboBox* modelBox;
    QLabel* depthState;
    QPushButton* wholeButton;
    QPushButton* frameButton;
    std::vector<std::function<void()>> updates;
    std::vector<QWidget*> needShot; // off without footage or while something runs
    bool updating = false;

    void sync();
    void fillModels();
    void say(const QString& text);
    void section(const QString& title);
    void number(const QString& label, const char* name, const std::function<double(const Spatial::Scene&)>& get,
                const std::function<void(Spatial::Scene&, double)>& put, double low, double high, double step, int decimals, const QString& tip = {});
    void toggle(const QString& label, const char* name, const std::function<bool(const Spatial::Scene&)>& get,
                const std::function<void(Spatial::Scene&, bool)>& put, const QString& tip = {});
    QComboBox* choice(const QString& label, const char* name, const QStringList& items, const std::function<int(const Spatial::Scene&)>& get,
                      const std::function<void(Spatial::Scene&, int)>& put, const QString& tip = {});
    QPushButton* action(const QString& text, const char* name, const QString& tip, const std::function<void()>& run);
    void buildDepth();
};
