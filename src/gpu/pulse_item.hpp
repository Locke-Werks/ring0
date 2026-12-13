// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QColor>
#include <QQuickItem>
#include <QStringList>
#include <QVariant>
#include <QtQml/qqmlregistration.h>

#include <vector>

// Timeline canvas behind PulseStrip. Marks are binned into pixel columns per
// lane on every rebuild, so the vertex count follows the width of the strip and
// not the number of marks: 200k marks cost the same to draw as 2k.
class PulseItem : public QQuickItem {
    Q_OBJECT
    QML_NAMED_ELEMENT(PulseCanvas)
    Q_PROPERTY(QColor hue READ hue WRITE setHue NOTIFY hueChanged)
    Q_PROPERTY(double from READ from WRITE setFrom NOTIFY fromChanged)
    Q_PROPERTY(double to READ to WRITE setTo NOTIFY toChanged)
    Q_PROPERTY(int laneCount READ laneCount WRITE setLaneCount NOTIFY laneCountChanged)
    Q_PROPERTY(QVariantList marks READ marks WRITE setMarks NOTIFY marksChanged)
    Q_PROPERTY(int markCount READ markCount NOTIFY marksChanged)
    // Earliest and latest mark time, for a "fit all" action.
    Q_PROPERTY(double firstTime READ firstTime NOTIFY marksChanged)
    Q_PROPERTY(double lastTime READ lastTime NOTIFY marksChanged)

public:
    explicit PulseItem(QQuickItem* parent = nullptr);

    QColor hue() const { return hue_; }
    void setHue(const QColor& c);
    double from() const { return from_; }
    void setFrom(double v);
    double to() const { return to_; }
    void setTo(double v);
    int laneCount() const { return lane_count_; }
    void setLaneCount(int n);
    QVariantList marks() const { return source_; }
    void setMarks(const QVariantList& m);
    int markCount() const { return int(marks_.size()); }
    double firstTime() const { return marks_.empty() ? 0 : marks_.front().t; }
    double lastTime() const { return marks_.empty() ? 0 : marks_.back().t; }

    // Nearest mark to an item-local point within maxPx horizontally, restricted
    // to the lane under y. Returns the original mark object, or undefined.
    Q_INVOKABLE QVariant nearest(double x, double y, double maxPx = 8) const;
    // Number of marks inside [t0, t1], all lanes.
    Q_INVOKABLE int countBetween(double t0, double t1) const;

signals:
    void hueChanged();
    void fromChanged();
    void toChanged();
    void laneCountChanged();
    void marksChanged();

protected:
    QSGNode* updatePaintNode(QSGNode* old, UpdatePaintNodeData*) override;
    void geometryChange(const QRectF& now, const QRectF& before) override;

private:
    struct Mark {
        double t;
        double dur;
        int lane;
        int level;
        int index;   // into source_
    };

    QColor hue_ = QColor(0xd6, 0x26, 0x2a);
    double from_ = 0, to_ = 1;
    int lane_count_ = 1;
    QVariantList source_;
    std::vector<Mark> marks_;   // sorted by t
    double max_dur_ = 0;        // longest dur, bounds the backward search for bars
};
