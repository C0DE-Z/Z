#pragma once

#include "ui/spatial/spatialeditor.h"

#include <QWidget>

class QFormLayout;
class QLabel;
class QTabWidget;
class QToolButton;
class QTreeWidget;
class QTreeWidgetItem;

// what is in the scene, and the settings of whatever is selected
class SpatialPanel : public QWidget {
    Q_OBJECT
public:
    SpatialPanel(SpatialEditor* editor, class SpatialViewport* view, QWidget* parent = nullptr);
    class FootagePage* footage() const { return footagePage; }
    // the footage page belongs to the analysis tools
    QTabWidget* pages() const { return tabs; }

signals:
    void focusRequested();
    void lookThroughRequested();

private:
    // a form that follows the scene without being rebuilt for every value
    struct Form {
        QFormLayout* layout = nullptr;
        std::vector<std::function<void()>> updates;
    };
    SpatialEditor* editor;
    QTreeWidget* tree;
    QTabWidget* tabs;
    QWidget* properties = nullptr;
    QWidget* world = nullptr;
    class FootagePage* footagePage = nullptr;
    Form objectForm, worldForm;
    QString builtFor;
    bool updating = false;

    void rebuildTree();
    void syncSelection();
    void rebuildProperties();
    void buildWorld();
    void sync();
    void showTreeMenu(const QPoint& at);
    bool eventFilter(QObject* watched, QEvent* event) override;

    using Get = std::function<double(const Spatial::Object&)>;
    using Put = std::function<void(Spatial::Object&, double)>;
    void section(Form& form, const QString& title);
    void keyed(Form& form, const QString& label, const std::vector<Spatial::Property>& properties);
    void keyedColor(Form& form, const QString& label);
    void number(Form& form, const QString& label, const char* name, const Get& get, const Put& put, double low, double high, double step, int decimals,
                const QString& tip = {});
    void toggle(Form& form, const QString& label, const char* name, const std::function<bool(const Spatial::Object&)>& get,
                const std::function<void(Spatial::Object&, bool)>& put, const QString& tip = {});
    void worldNumber(const QString& label, const char* name, const std::function<double(const Spatial::Scene&)>& get,
                     const std::function<void(Spatial::Scene&, double)>& put, double low, double high, double step, int decimals, const QString& tip = {});
    void worldToggle(const QString& label, const char* name, const std::function<bool(const Spatial::Scene&)>& get,
                     const std::function<void(Spatial::Scene&, bool)>& put, const QString& tip = {});
    void worldColor(const QString& label, const char* name, const std::function<QColor(const Spatial::Scene&)>& get,
                    const std::function<void(Spatial::Scene&, const QColor&)>& put);
    QToolButton* keyButton(Form& form, const std::vector<Spatial::Property>& properties);
};
