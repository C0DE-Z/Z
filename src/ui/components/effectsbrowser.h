#ifndef EFFECTSBROWSER_H
#define EFFECTSBROWSER_H

#include <QWidget>
#include <QComboBox>
#include <QTreeWidget>
#include <QLineEdit>
#include <QVBoxLayout>
#include <QLabel>
#include <QString>

class QPushButton;

// ignore wheel input to prevent accidental effect retargeting
class EffectTargetCombo final : public QComboBox {
public:
    explicit EffectTargetCombo(QWidget* parent);
protected:
    void wheelEvent(QWheelEvent*) override;
    void paintEvent(QPaintEvent*) override;
};

class EffectsBrowser : public QWidget {
    Q_OBJECT
public:
    explicit EffectsBrowser(QWidget* parent = nullptr);
    void populateEffects();
    void focusSearch();
    void setTarget(const QString& clip, const QString& layer, bool layerScope, bool locked, int activeCount);
    QTreeWidget* getTreeWidget() const { return effectsTree; }

signals:
    void effectRequested(const QString& pluginId);
    void activeEffectsRequested();
    void scopeRequested(bool layer);

private slots:
    void onSearchTextChanged(const QString& text);
    void updateApplyButton();
    void applyCurrent();

private:
    QTreeWidget* effectsTree;
    QLineEdit* searchBar;
    QComboBox* target;
    QPushButton* stackButton;
    QPushButton* applyButton;
    QLabel* hint;
    bool hasTarget = false;
    bool targetLocked = false;
    bool eventFilter(QObject* watched, QEvent* event) override;
};

#endif
