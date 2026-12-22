#ifndef SCOPESPANEL_H
#define SCOPESPANEL_H

#include <QImage>
#include <QWidget>

#include <array>

class QComboBox;
class QLabel;

// scopes sample a downscaled monitor image composited over black
class ScopesPanel : public QWidget {
    Q_OBJECT
public:
    enum Mode { Waveform, Parade, Vectorscope, Histogram, ModeCount };

    // what the scopes measured (also used by the tests)
    struct Stats {
        int pixels = 0;
        double lumaMean = 0.0;      // BT.709 Y', 0..1
        double lumaMin = 1.0;
        double lumaMax = 0.0;
        double chromaMean = 0.0;    // mean |(cb, cr)|, 0..~0.6
        double hueDegrees = 0.0;    // angle of the mean (cb, cr): 0 = +cb (blue), 90 = +cr (red)
        std::array<int, 256> luma{};
        std::array<int, 256> red{};
        std::array<int, 256> green{};
        std::array<int, 256> blue{};
    };

    explicit ScopesPanel(QWidget* parent = nullptr);

    // a new frame (top-down rgba, straight alpha; composited over black)
    void setFrame(const QImage& frame);
    void setMode(Mode mode);
    Mode mode() const { return current; }
    const Stats& stats() const { return measured; }
    static Stats analyze(const QImage& frame);
    // where a colour lands on the vectorscope, as (cb, cr) in -0.5..0.5
    static QPointF chromaOf(double r, double g, double b);
    // the scope as drawn (tests and screenshots)
    QImage render(QSize size) const;

signals:
    void modeChanged(int mode);

private:
    class View;
    View* view = nullptr;
    QComboBox* modeBox = nullptr;
    QLabel* readout = nullptr;
    Mode current = Waveform;
    QImage frame;
    Stats measured;
    void updateReadout();
};

#endif // SCOPESPANEL_H
