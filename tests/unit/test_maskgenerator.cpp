#include "engine/maskgenerator.h"
#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstdlib>
#include <iostream>

void testOddWidthMaskUsesPackedRows() {
    ClipMask rectangle = MaskGenerator::createRectangleMask("rectangle");
    rectangle.feather = 0.0;
    rectangle.mode = MaskMode::Intersect;

    const auto pixels = MaskGenerator::renderMask(7, 5, {rectangle}, 0.0);
    assert(pixels.size() == 35);
    assert(pixels[2 * 7 + 3] > 0);
    assert(pixels[0] == 0);
}

void testSingleIntersectMaskRendersNormally() {
    ClipMask ellipse = MaskGenerator::createEllipseMask("ellipse");
    ellipse.feather = 0.0;
    ellipse.mode = MaskMode::Intersect;

    const auto pixels = MaskGenerator::renderMask(9, 7, {ellipse}, 0.0);
    assert(pixels.size() == 63);
    assert(pixels[3 * 9 + 4] > 0);
    assert(pixels.front() == 0);
}

void testBezierHandlesChangeTheRenderedContour() {
    const std::vector<MaskPoint> points = {
        {0.25f, 0.25f, 0, 0, 0.25f, 0.0f},
        {0.75f, 0.25f, 0.0f, 0.25f, 0, 0},
        {0.75f, 0.75f, 0, 0, 0, 0},
        {0.25f, 0.75f, 0, 0, 0, 0}
    };
    ClipMask bezier = MaskGenerator::createPolygonMask("bezier", points);
    bezier.shapeType = MaskShapeType::Bezier;
    bezier.feather = 0.0;
    ClipMask polygon = bezier;
    polygon.shapeType = MaskShapeType::Polygon;
    assert(MaskGenerator::renderMask(80, 80, {bezier}, 0.0) !=
        MaskGenerator::renderMask(80, 80, {polygon}, 0.0));
}

void testMasksCanTargetIndividualEffects() {
    // An effect is limited only by the masks it references.
    ClipMask rectangle = MaskGenerator::createRectangleMask("targeted");
    rectangle.feather = 0.0;
    const std::vector<ClipMask> masks = {rectangle};
    const auto targeted = MaskGenerator::renderSelection(9, 7,
        MaskGenerator::effectUses(masks, {{"targeted", false}}), 0.0);
    assert(targeted.size() == 63);
    assert(targeted[3 * 9 + 4] > 0);
    assert(MaskGenerator::effectUses(masks, {}).empty());
    assert(MaskGenerator::renderSelection(9, 7, MaskGenerator::effectUses(masks, {{"another-mask", false}}), 0.0).empty());
}

void testMaskAssignmentsDistinguishEffectInstances() {
    // Two instances of one effect each have their own references: the same
    // mask can keep one inside and the other outside.
    ClipMask mask = MaskGenerator::createRectangleMask("shared");
    mask.feather = 0.0;
    const std::vector<ClipMask> masks = {mask};
    AppliedEffect first;
    first.instanceId = "blur-instance-1";
    first.pluginId = "gaussian_blur";
    first.maskRefs = {{"shared", false}};
    AppliedEffect second = first;
    second.instanceId = "blur-instance-2";
    second.maskRefs = {{"shared", true}};
    const auto inside = MaskGenerator::renderSelection(9, 7, MaskGenerator::effectUses(masks, first.maskRefs), 0.0);
    const auto outside = MaskGenerator::renderSelection(9, 7, MaskGenerator::effectUses(masks, second.maskRefs), 0.0);
    assert(inside.size() == 63 && outside.size() == 63);
    assert(inside[3 * 9 + 4] == 255 && outside[3 * 9 + 4] == 0);
    assert(inside[0] == 0 && outside[0] == 255);
    assert(MaskGenerator::selectionSignature(9, 7, MaskGenerator::effectUses(masks, first.maskRefs), 0.0) !=
        MaskGenerator::selectionSignature(9, 7, MaskGenerator::effectUses(masks, second.maskRefs), 0.0));
    // Disabled masks and clip masks never limit effects.
    std::vector<ClipMask> off = masks;
    off[0].enabled = false;
    assert(MaskGenerator::effectUses(off, first.maskRefs).empty());
    std::vector<ClipMask> clipMask = masks;
    clipMask[0].maskSourceClip = true;
    assert(MaskGenerator::effectUses(clipMask, first.maskRefs).empty());
}

void testMaskBlendModesUseAlphaCompositing() {
    ClipMask first = MaskGenerator::createRectangleMask("first");
    first.feather = 0.0;
    first.opacity = 0.5;
    const auto compositeWith = [&first](MaskMode mode) {
        ClipMask second = first;
        second.mode = mode;
        return MaskGenerator::renderMask(32, 24, {first, second}, 0.0);
    };
    const size_t center = 12 * 32 + 16;
    // a = b = 127/255. Expected values are the rounded analytic results:
    // add a+b-ab = 191.0, subtract a(1-b) = 63.75, intersect ab = 63.25,
    // difference a(1-b)+b(1-a) = 127.5 (integer maths gives 127).
    assert(compositeWith(MaskMode::Add)[center] == 191);
    assert(compositeWith(MaskMode::Subtract)[center] == 64);
    assert(compositeWith(MaskMode::Intersect)[center] == 63);
    assert(compositeWith(MaskMode::Difference)[center] == 127);
}

void testOpacityAndExpansion() {
    ClipMask base = MaskGenerator::createRectangleMask("expansion");
    base.feather = 0.0;
    const auto countCoverage = [](const std::vector<uint8_t>& pixels) {
        return std::count_if(pixels.begin(), pixels.end(), [](uint8_t value) { return value > 0; });
    };
    const auto original = MaskGenerator::renderMask(64, 64, {base}, 0.0);
    base.expansion = 5.0;
    const auto expanded = MaskGenerator::renderMask(64, 64, {base}, 0.0);
    base.expansion = -5.0;
    const auto contracted = MaskGenerator::renderMask(64, 64, {base}, 0.0);
    base.expansion = 0.0;
    base.opacity = 0.0;
    const auto invisible = MaskGenerator::renderMask(64, 64, {base}, 0.0);
    assert(countCoverage(expanded) > countCoverage(original));
    assert(countCoverage(contracted) < countCoverage(original));
    assert(countCoverage(invisible) == 0);
}

void testInvalidSizeReturnsNoMask() {
    const auto pixels = MaskGenerator::renderMask(0, 10, {}, 0.0);
    assert(pixels.empty());
}

void testPolygonPositionMovesTheRenderedMask() {
    const std::vector<MaskPoint> points = {
        {0.25f, 0.25f, 0, 0, 0, 0}, {0.75f, 0.25f, 0, 0, 0, 0},
        {0.75f, 0.75f, 0, 0, 0, 0}, {0.25f, 0.75f, 0, 0, 0, 0}
    };
    ClipMask polygon = MaskGenerator::createPolygonMask("polygon", points);
    polygon.posX = 0.25;
    polygon.feather = 0.0;
    const auto pixels = MaskGenerator::renderMask(100, 100, {polygon}, 0.0);
    assert(pixels[50 * 100 + 25] > 0);
    assert(pixels[50 * 100 + 75] == 0);
}

void testOutlineFallbackReturnsEditablePolygon() {
    DetectionBox box;
    box.x = 0.2f;
    box.y = 0.3f;
    box.w = 0.4f;
    box.h = 0.2f;
    bool usedComputerVision = true;
    const auto points = MaskGenerator::traceObjectOutline({}, box, &usedComputerVision);
    assert(points.size() >= 3);
    assert(!usedComputerVision);
    assert(points.front().x >= 0.19f && points.front().x <= 0.21f);
}


namespace {
size_t coverage(const std::vector<uint8_t>& pixels) {
    return static_cast<size_t>(std::count_if(pixels.begin(), pixels.end(), [](uint8_t v) { return v > 127; }));
}
} // namespace

void testFirstMaskModeIsHonoured() {
    ClipMask hole = MaskGenerator::createRectangleMask("hole");
    hole.feather = 0.0;
    hole.mode = MaskMode::Subtract;
    const auto pixels = MaskGenerator::renderMask(40, 40, {hole}, 0.0);
    assert(pixels[20 * 40 + 20] == 0);   // inside the rectangle is removed
    assert(pixels[1 * 40 + 1] == 255);   // the rest of the frame stays selected
}

void testCombinationModesAndOrder() {
    ClipMask left = MaskGenerator::createRectangleMask("left");
    left.feather = 0.0;
    left.posX = 0.4;
    ClipMask right = left;
    right.id = "right";
    right.posX = 0.6;
    const int w = 100;
    const int h = 40;
    const size_t leftOnly = 20 * w + 20;
    const size_t overlap = 20 * w + 50;
    const size_t rightOnly = 20 * w + 80;
    const auto run = [&](MaskMode mode) {
        ClipMask second = right;
        second.mode = mode;
        return MaskGenerator::renderMask(w, h, {left, second}, 0.0);
    };
    const auto add = run(MaskMode::Add);
    assert(add[leftOnly] == 255 && add[overlap] == 255 && add[rightOnly] == 255);
    const auto subtract = run(MaskMode::Subtract);
    assert(subtract[leftOnly] == 255 && subtract[overlap] == 0 && subtract[rightOnly] == 0);
    const auto intersect = run(MaskMode::Intersect);
    assert(intersect[leftOnly] == 0 && intersect[overlap] == 255 && intersect[rightOnly] == 0);
    const auto difference = run(MaskMode::Difference);
    assert(difference[leftOnly] == 255 && difference[overlap] == 0 && difference[rightOnly] == 255);

    // Order matters for non-commutative modes: subtracting the left mask
    // from the right one keeps the right-only region instead.
    ClipMask first = right;
    ClipMask second = left;
    second.mode = MaskMode::Subtract;
    const auto reversed = MaskGenerator::renderMask(w, h, {first, second}, 0.0);
    assert(reversed[rightOnly] == 255 && reversed[leftOnly] == 0);
}

void testInvertedAndDisabledMasks() {
    ClipMask mask = MaskGenerator::createRectangleMask("inverted");
    mask.feather = 0.0;
    mask.inverted = true;
    const auto pixels = MaskGenerator::renderMask(40, 40, {mask}, 0.0);
    assert(pixels[20 * 40 + 20] == 0 && pixels[0] == 255);
    mask.enabled = false;
    assert(MaskGenerator::renderMask(40, 40, {mask}, 0.0).empty());
    assert(MaskGenerator::signature(40, 40, {mask}, 0.0) == 0);
}

void testOpenAndDegeneratePathsSelectNothing() {
    ClipMask open = MaskGenerator::createPolygonMask("open", MaskPath::rectanglePoints());
    open.feather = 0.0;
    open.closed = false;
    const auto pixels = MaskGenerator::renderMask(40, 40, {open}, 0.0);
    assert(pixels.size() == 1600 && coverage(pixels) == 0);
    ClipMask line = MaskGenerator::createPolygonMask("line", {{0.2f, 0.2f}, {0.8f, 0.8f}});
    assert(coverage(MaskGenerator::renderMask(40, 40, {line}, 0.0)) == 0);
    // An inverted empty mask selects everything.
    line.inverted = true;
    line.feather = 0.0;
    assert(coverage(MaskGenerator::renderMask(40, 40, {line}, 0.0)) == 1600);
}

void testFeatherAndExpansionAreResolutionIndependent() {
    ClipMask mask = MaskGenerator::createRectangleMask("scaled");
    mask.feather = 20.0;
    mask.expansion = 30.0;
    const auto fractionAt = [&](int w, int h) {
        const double scale = h / MaskGenerator::kReferenceHeight;
        const auto pixels = MaskGenerator::renderMask(w, h, {mask}, 0.0, false, scale);
        return static_cast<double>(coverage(pixels)) / (static_cast<double>(w) * h);
    };
    const double small = fractionAt(320, 180);
    const double large = fractionAt(1280, 720);
    assert(std::abs(small - large) < 0.01);
    // Without scaling, a fixed pixel expansion would grow the small render far more.
    const auto unscaled = MaskGenerator::renderMask(320, 180, {mask}, 0.0);
    assert(static_cast<double>(coverage(unscaled)) / (320.0 * 180.0) > small + 0.05);
}

void testFeatherSoftensEdges() {
    ClipMask mask = MaskGenerator::createRectangleMask("soft");
    mask.feather = 0.0;
    const auto hard = MaskGenerator::renderMask(100, 100, {mask}, 0.0);
    mask.feather = 8.0;
    const auto soft = MaskGenerator::renderMask(100, 100, {mask}, 0.0);
    const auto partial = [](const std::vector<uint8_t>& pixels) {
        return std::count_if(pixels.begin(), pixels.end(), [](uint8_t v) { return v > 10 && v < 245; });
    };
    assert(partial(soft) > partial(hard) * 4);
    assert(soft[50 * 100 + 50] == 255);
}

void testAnimatedPathRendersBetweenKeys() {
    ClipMask mask = MaskGenerator::createPolygonMask("animated", MaskPath::rectanglePoints());
    mask.feather = 0.0;
    auto shifted = MaskPath::rectanglePoints();
    for (auto& p : shifted) p.x -= 0.2f;
    MaskPath::setKeyframe(mask.pathKeyframes, 0.0, MaskPath::rectanglePoints());
    MaskPath::setKeyframe(mask.pathKeyframes, 2.0, shifted);
    const auto atStart = MaskGenerator::renderMask(100, 100, {mask}, 0.0);
    const auto atMiddle = MaskGenerator::renderMask(100, 100, {mask}, 1.0);
    const auto atEnd = MaskGenerator::renderMask(100, 100, {mask}, 2.0);
    // Column 70 is inside at the start, column 10 only at the end.
    assert(atStart[50 * 100 + 70] == 255 && atStart[50 * 100 + 10] == 0);
    assert(atEnd[50 * 100 + 10] == 255 && atEnd[50 * 100 + 70] == 0);
    assert(atMiddle[50 * 100 + 60] == 255 && atMiddle[50 * 100 + 70] == 0);
    assert(MaskGenerator::signature(100, 100, {mask}, 0.0) != MaskGenerator::signature(100, 100, {mask}, 1.0));
}

void testSourceClipMasksAreSeparateFromEffectMasks() {
    ClipMask clipMask = MaskGenerator::createRectangleMask("clip");
    clipMask.maskSourceClip = true;
    clipMask.feather = 0.0;
    assert(MaskGenerator::renderMask(20, 20, {clipMask}, 0.0).empty());
    const std::vector<ClipMask> masks = {clipMask};
    assert(MaskGenerator::effectUses(masks, {{"clip", false}}).empty());
    const auto alpha = MaskGenerator::renderMask(20, 20, {clipMask}, 0.0, true);
    assert(alpha.size() == 400 && alpha[10 * 20 + 10] == 255 && alpha[0] == 0);
}

void testConvertToPathMatchesParametricShape() {
    ClipMask rectangle = MaskGenerator::createRectangleMask("rect");
    rectangle.feather = 0.0;
    rectangle.rotation = 20.0;
    rectangle.posX = 0.45;
    const auto before = MaskGenerator::renderMask(120, 80, {rectangle}, 0.0);
    MaskGenerator::convertToPath(rectangle);
    assert(rectangle.shapeType == MaskShapeType::Polygon && rectangle.points.size() == 4);
    const auto after = MaskGenerator::renderMask(120, 80, {rectangle}, 0.0);
    assert(before == after);

    ClipMask ellipse = MaskGenerator::createEllipseMask("ellipse");
    ellipse.feather = 0.0;
    const size_t ellipseBefore = coverage(MaskGenerator::renderMask(200, 200, {ellipse}, 0.0));
    MaskGenerator::convertToPath(ellipse);
    assert(ellipse.shapeType == MaskShapeType::Bezier);
    const size_t ellipseAfter = coverage(MaskGenerator::renderMask(200, 200, {ellipse}, 0.0));
    assert(std::abs(static_cast<long>(ellipseBefore) - static_cast<long>(ellipseAfter)) < 60);
}

void testRasterSizeKeepsSourceAspect() {
    assert(MaskGenerator::rasterSize(800, 600, 1920, 1080) == QSize(1067, 600));
    assert(MaskGenerator::rasterSize(1920, 1080, 1920, 1080) == QSize(1920, 1080));
    assert(MaskGenerator::rasterSize(640, 480, 0, 0) == QSize(640, 480));
}

void testExcludeMasksBlockEffectsAndPunchHoles() {
    ClipMask hole = MaskGenerator::createRectangleMask("hole");
    hole.feather = 0.0;
    hole.excludeRegion = true;
    // Effects off inside the mask: the effect runs everywhere except there.
    const auto blocked = MaskGenerator::renderMask(40, 40, {hole}, 0.0);
    const std::vector<ClipMask> holeOnly = {hole};
    assert(MaskGenerator::renderSelection(40, 40, MaskGenerator::effectUses(holeOnly, {{"hole", true}}), 0.0) == blocked);
    assert(blocked.size() == 1600 && blocked[20 * 40 + 20] == 0 && blocked[1 * 40 + 1] == 255);

    // Clip "remove inside" is the exact opposite of "cut out".
    hole.maskSourceClip = true;
    ClipMask keep = hole;
    keep.excludeRegion = false;
    const auto removed = MaskGenerator::renderMask(40, 40, {hole}, 0.0, true);
    const auto cutOut = MaskGenerator::renderMask(40, 40, {keep}, 0.0, true);
    for (size_t i = 0; i < removed.size(); ++i) assert(removed[i] == 255 - cutOut[i]);

    // Keep + exclude: the excluded area is removed from the kept area,
    // regardless of list order.
    ClipMask big = MaskGenerator::createRectangleMask("big");
    big.feather = 0.0;
    big.scaleX = big.scaleY = 1.8;
    ClipMask small = MaskGenerator::createRectangleMask("small");
    small.feather = 0.0;
    small.scaleX = small.scaleY = 0.4;
    small.excludeRegion = true;
    for (const auto& order : {std::vector<ClipMask>{big, small}, std::vector<ClipMask>{small, big}}) {
        const auto ring = MaskGenerator::renderMask(100, 100, order, 0.0);
        assert(ring[50 * 100 + 50] == 0);   // centre excluded
        assert(ring[50 * 100 + 20] == 255); // inside the big mask
        assert(ring[2 * 100 + 2] == 0);     // outside every mask
    }
    // Changing the setting changes the cached signature.
    assert(MaskGenerator::signature(40, 40, {hole}, 0.0, true) !=
        MaskGenerator::signature(40, 40, {keep}, 0.0, true));
}

int main() {
    testOddWidthMaskUsesPackedRows();
    testSingleIntersectMaskRendersNormally();
    testBezierHandlesChangeTheRenderedContour();
    testMasksCanTargetIndividualEffects();
    testMaskAssignmentsDistinguishEffectInstances();
    testMaskBlendModesUseAlphaCompositing();
    testOpacityAndExpansion();
    testInvalidSizeReturnsNoMask();
    testPolygonPositionMovesTheRenderedMask();
    testOutlineFallbackReturnsEditablePolygon();
    testFirstMaskModeIsHonoured();
    testCombinationModesAndOrder();
    testInvertedAndDisabledMasks();
    testOpenAndDegeneratePathsSelectNothing();
    testFeatherAndExpansionAreResolutionIndependent();
    testFeatherSoftensEdges();
    testAnimatedPathRendersBetweenKeys();
    testSourceClipMasksAreSeparateFromEffectMasks();
    testConvertToPathMatchesParametricShape();
    testRasterSizeKeepsSourceAspect();
    testExcludeMasksBlockEffectsAndPunchHoles();
    std::cout << "[PASS] MaskGenerator tests\n";
    return 0;
}
