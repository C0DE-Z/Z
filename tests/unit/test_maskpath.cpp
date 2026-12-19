#include "core/maskpath.h"
#include "test_checks.h"
#include <cmath>
#include <iostream>

namespace {
bool near(double a, double b, double tolerance = 1e-4) { return std::abs(a - b) <= tolerance; }

std::vector<MaskPoint> square(float offset = 0.0f) {
    auto points = MaskPath::rectanglePoints();
    for (auto& p : points) p.x += offset;
    return points;
}
} // namespace

void testEvaluateWithoutKeysReturnsBase() {
    const auto base = square();
    const auto result = MaskPath::evaluate({}, base, 3.0);
    Z_REQUIRE(result.size() == 4 && near(result[1].x, 0.75));
}

void testLinearPathInterpolation() {
    std::vector<MaskPathKeyframe> keys;
    MaskPath::setKeyframe(keys, 2.0, square(0.2f));
    MaskPath::setKeyframe(keys, 0.0, square());
    Z_REQUIRE(keys.size() == 2 && keys.front().time == 0.0); // kept sorted
    const auto middle = MaskPath::evaluate(keys, {}, 1.0);
    Z_REQUIRE(near(middle[0].x, 0.35));
    Z_REQUIRE(near(MaskPath::evaluate(keys, {}, -5.0)[0].x, 0.25)); // clamps before first key
    Z_REQUIRE(near(MaskPath::evaluate(keys, {}, 9.0)[0].x, 0.45));  // clamps after last key
}

void testStepAndEasedInterpolation() {
    std::vector<MaskPathKeyframe> keys;
    MaskPath::setKeyframe(keys, 0.0, square(), InterpolationMode::Step);
    MaskPath::setKeyframe(keys, 1.0, square(0.4f));
    Z_REQUIRE(near(MaskPath::evaluate(keys, {}, 0.9)[0].x, 0.25));
    keys.front().mode = InterpolationMode::Bezier;
    const double eased = MaskPath::evaluate(keys, {}, 0.25)[0].x - 0.25;
    Z_REQUIRE(eased > 0.0 && eased < 0.1); // smoothstep(0.25) = 0.156 -> 0.0625 offset
    Z_REQUIRE(near(MaskPath::evaluate(keys, {}, 0.5)[0].x, 0.45));
}

void testIncompatibleTopologyIsHeldNotBlended() {
    std::vector<MaskPathKeyframe> keys;
    MaskPath::setKeyframe(keys, 0.0, square());
    auto pentagon = square(0.1f);
    pentagon.push_back({0.5f, 0.9f});
    MaskPath::setKeyframe(keys, 1.0, pentagon);
    bool held = false;
    const auto result = MaskPath::evaluate(keys, {}, 0.5, &held);
    Z_REQUIRE(held && result.size() == 4 && near(result[0].x, 0.25));
    const auto atEnd = MaskPath::evaluate(keys, {}, 1.0, &held);
    Z_REQUIRE(!held && atEnd.size() == 5);
}

void testKeyframeEditing() {
    std::vector<MaskPathKeyframe> keys;
    MaskPath::setKeyframe(keys, 1.0, square());
    MaskPath::setKeyframe(keys, 1.0005, square(0.1f)); // same key, replaced
    Z_REQUIRE(keys.size() == 1 && near(keys[0].points[0].x, 0.35));
    Z_REQUIRE(MaskPath::hasKeyframeAt(keys, 1.0));
    Z_REQUIRE(MaskPath::removeKeyframe(keys, 1.0));
    Z_REQUIRE(keys.empty() && !MaskPath::removeKeyframe(keys, 1.0));
}

void testRetimeKeepsAnimationContinuous() {
    std::vector<MaskPathKeyframe> keys;
    MaskPath::setKeyframe(keys, 0.0, square());
    MaskPath::setKeyframe(keys, 4.0, square(0.4f));
    const auto expected = MaskPath::evaluate(keys, {}, 3.0);
    MaskPath::retime(keys, {}, 1.0);
    Z_REQUIRE(keys.size() == 2 && near(keys.front().time, 0.0) && near(keys.back().time, 3.0));
    Z_REQUIRE(near(MaskPath::evaluate(keys, {}, 2.0)[0].x, expected[0].x));

    AnimationCurve curve;
    curve.insertKeyframe(0.0, 0.0);
    curve.insertKeyframe(10.0, 100.0);
    const double before = curve.evaluate(7.0);
    MaskPath::retime(curve, 5.0);
    Z_REQUIRE(curve.getKeyframes().size() == 2);
    Z_REQUIRE(near(curve.getKeyframes().front().time, 0.0) && near(curve.getKeyframes().front().value, 50.0));
    Z_REQUIRE(near(curve.evaluate(2.0), before));
}

void testInsertPointPreservesStraightAndCurvedSegments() {
    auto points = square();
    const int index = MaskPath::insertPoint(points, true, 0, 0.5f);
    Z_REQUIRE(index == 1 && points.size() == 5);
    Z_REQUIRE(near(points[1].x, 0.5) && near(points[1].y, 0.25) && !MaskPath::isSmooth(points[1]));

    // Closing segment (last -> first) appends at the end.
    auto closed = square();
    Z_REQUIRE(MaskPath::insertPoint(closed, true, 3, 0.5f) == 4);
    Z_REQUIRE(near(closed[4].x, 0.25) && near(closed[4].y, 0.5));
    auto open = square();
    Z_REQUIRE(MaskPath::insertPoint(open, false, 3, 0.5f) == -1);

    // A curved segment is split without changing its midpoint.
    auto curve = MaskPath::ellipsePoints();
    const int curvedIndex = MaskPath::insertPoint(curve, true, 0, 0.5f);
    const float radius = std::hypot(curve[curvedIndex].x - 0.5f, curve[curvedIndex].y - 0.5f);
    Z_REQUIRE(near(radius, 0.25, 0.002));
    Z_REQUIRE(MaskPath::isSmooth(curve[curvedIndex]));
}

void testNearestSegment() {
    const auto points = square();
    float t = 0.0f;
    float distance = 0.0f;
    Z_REQUIRE(MaskPath::nearestSegment(points, true, 0.5f, 0.24f, &t, &distance) == 0);
    Z_REQUIRE(near(t, 0.5, 0.05) && distance < 0.02f);
    Z_REQUIRE(MaskPath::nearestSegment(points, true, 0.2f, 0.5f) == 3);
    Z_REQUIRE(MaskPath::nearestSegment(points, false, 0.2f, 0.5f) != 3);
    Z_REQUIRE(MaskPath::nearestSegment({}, true, 0.5f, 0.5f) == -1);
}

void testRemoveAndToggleVertices() {
    auto points = square();
    Z_REQUIRE(MaskPath::removePoint(points, 1));
    Z_REQUIRE(points.size() == 3 && !MaskPath::removePoint(points, 0)); // keeps a valid shape
    Z_REQUIRE(!MaskPath::removePoint(points, 7, 0));

    auto smooth = square();
    MaskPath::toggleSmooth(smooth, true, 1);
    Z_REQUIRE(MaskPath::isSmooth(smooth[1]));
    Z_REQUIRE(near(smooth[1].inHandleX, -smooth[1].outHandleX) && near(smooth[1].inHandleY, -smooth[1].outHandleY));
    MaskPath::toggleSmooth(smooth, true, 1);
    Z_REQUIRE(!MaskPath::isSmooth(smooth[1]));
    MaskPath::toggleSmooth(smooth, false, 0); // open endpoint still gets a tangent
    Z_REQUIRE(MaskPath::isSmooth(smooth[0]));
}

void testFreehandSimplification() {
    std::vector<MaskPoint> stroke;
    for (int i = 0; i <= 200; ++i) {
        const double angle = 2.0 * 3.14159265358979 * i / 200.0;
        stroke.push_back({static_cast<float>(0.5 + 0.3 * std::cos(angle)), static_cast<float>(0.5 + 0.3 * std::sin(angle))});
    }
    const auto simplified = MaskPath::simplify(stroke, 0.004f, 48);
    Z_REQUIRE(simplified.size() >= 8 && simplified.size() <= 48);
    for (const auto& p : simplified) {
        Z_REQUIRE(near(std::hypot(p.x - 0.5f, p.y - 0.5f), 0.3, 0.01));
    }
    std::vector<MaskPoint> straight;
    for (int i = 0; i < 50; ++i) straight.push_back({i / 50.0f, 0.5f});
    straight.push_back({0.5f, 0.9f});
    const auto line = MaskPath::simplify(straight, 0.01f);
    Z_REQUIRE(line.size() == 3);
}

int main() {
    testEvaluateWithoutKeysReturnsBase();
    testLinearPathInterpolation();
    testStepAndEasedInterpolation();
    testIncompatibleTopologyIsHeldNotBlended();
    testKeyframeEditing();
    testRetimeKeepsAnimationContinuous();
    testInsertPointPreservesStraightAndCurvedSegments();
    testNearestSegment();
    testRemoveAndToggleVertices();
    testFreehandSimplification();
    std::cout << "[PASS] MaskPath tests\n";
    return 0;
}
