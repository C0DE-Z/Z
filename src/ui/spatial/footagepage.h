#pragma once

#include "ui/spatial/depthmodels.h"
#include "ui/spatial/spatialeditor.h"
#include "ui/spatial/spatialtask.h"

#include <QWidget>

class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QListWidget;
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
    // surfaces
    void markSurface();              // corners appear over the footage
    void keepSurface(bool track);    // takes the corners as they are
    void trackSurface(const QString& id, bool backwards);
    void fixSurface();
    void findSurfaces();
    QString currentSurface() const;
    // camera
    void solveCamera();
    void levelFloor();
    void bakeCamera();
    void matchLight();
    // geometry
    void reconstruct(bool points);
    void exportGeometry();
    std::function<QString()> scanFolder; // where files made here go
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
    QListWidget* surfaces = nullptr;
    QPushButton* markButton = nullptr;
    QPushButton* keepButton = nullptr;
    QPushButton* trackButton = nullptr;
    QPushButton* fixButton = nullptr;
    QPushButton* dropButton = nullptr;
    QLabel* cameraState = nullptr;
    QComboBox* pointsBox = nullptr;
    QDoubleSpinBox* lensBox = nullptr;
    std::vector<QWidget*> needSolve;
    std::vector<QWidget*> needDepth;
    QPushButton* exportButton = nullptr;
    QString fixing; // the surface whose corners are being moved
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
    void buildSurfaces();
    void buildCamera();
    void buildGeometry();
    QWidget* rowOf(const std::vector<QWidget*>& widgets);
};
