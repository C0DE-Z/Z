#include "engine/maskgenerator.h"
#include <algorithm>
#include "test_checks.h"
#include <cmath>
#include <cstdlib>
#include <iostream>

void testOddWidthMaskUsesPackedRows() {
    ClipMask rectangle = MaskGenerator::createRectangleMask("rectangle");
    rectangle.feather = 0.0;
    rectangle.mode = MaskMode::Intersect;

    const auto pixels = MaskGenerator::renderMask(7, 5, {rectangle}, 0.0);
    Z_REQUIRE(pixels.size() == 35);
    Z_REQUIRE(pixels[2 * 7 + 3] > 0);
    Z_REQUIRE(pixels[0] == 0);
}

void testSingleIntersectMaskRendersNormally() {
    ClipMask ellipse = MaskGenerator::createEllipseMask("ellipse");
    ellipse.feather = 0.0;
    ellipse.mode = MaskMode::Intersect;

    const auto pixels = MaskGenerator::renderMask(9, 7, {ellipse}, 0.0);
    Z_REQUIRE(pixels.size() == 63);
    Z_REQUIRE(pixels[3 * 9 + 4] > 0);
    Z_REQUIRE(pixels.front() == 0);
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
    Z_REQUIRE(MaskGenerator::renderMask(80, 80, {bezier}, 0.0) !=
        MaskGenerator::renderMask(80, 80, {polygon}, 0.0));
}

void testMasksCanTargetIndividualEffects() {
    // An effect is limited only by the masks it references.
    ClipMask rectangle = MaskGenerator::createRectangleMask("targeted");
    rectangle.feather = 0.0;
    const std::vector<ClipMask> masks = {rectangle};
    const auto targeted = MaskGenerator::renderSelection(9, 7,
        MaskGenerator::effectUses(masks, {{"targeted", false}}), 0.0);
    Z_REQUIRE(targeted.size() == 63);
    Z_REQUIRE(targeted[3 * 9 + 4] > 0);
    Z_REQUIRE(MaskGenerator::effectUses(masks, {}).empty());
    Z_REQUIRE(MaskGenerator::renderSelection(9, 7, MaskGenerator::effectUses(masks, {{"another-mask", false}}), 0.0).empty());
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
    Z_REQUIRE(inside.size() == 63 && outside.size() == 63);
    Z_REQUIRE(inside[3 * 9 + 4] == 255 && outside[3 * 9 + 4] == 0);
    Z_REQUIRE(inside[0] == 0 && outside[0] == 255);
    Z_REQUIRE(MaskGenerator::selectionSignature(9, 7, MaskGenerator::effectUses(masks, first.maskRefs), 0.0) !=
        MaskGenerator::selectionSignature(9, 7, MaskGenerator::effectUses(masks, second.maskRefs), 0.0));
    // Disabled masks and clip masks never limit effects.
    std::vector<ClipMask> off = masks;
    off[0].enabled = false;
    Z_REQUIRE(MaskGenerator::effectUses(off, first.maskRefs).empty());
    std::vector<ClipMask> clipMask = masks;
    clipMask[0].maskSourceClip = true;
    Z_REQUIRE(MaskGenerator::effectUses(clipMask, first.maskRefs).empty());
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
    // Both masks are 127/255. Expected values include integer rounding.
    Z_REQUIRE(compositeWith(MaskMode::Add)[center] == 191);
    Z_REQUIRE(compositeWith(MaskMode::Subtract)[center] == 64);
    Z_REQUIRE(compositeWith(MaskMode::Intersect)[center] == 63);
    Z_REQUIRE(compositeWith(MaskMode::Difference)[center] == 127);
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
    Z_REQUIRE(countCoverage(expanded) > countCoverage(original));
    Z_REQUIRE(countCoverage(contracted) < countCoverage(original));
    Z_REQUIRE(countCoverage(invisible) == 0);
}

void testInvalidSizeReturnsNoMask() {
    const auto pixels = MaskGenerator::renderMask(0, 10, {}, 0.0);
    Z_REQUIRE(pixels.empty());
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
    Z_REQUIRE(pixels[50 * 100 + 25] > 0);
    Z_REQUIRE(pixels[50 * 100 + 75] == 0);
}

void testOutlineFallbackReturnsEditablePolygon() {
    DetectionBox box;
    box.x = 0.2f;
    box.y = 0.3f;
    box.w = 0.4f;
    box.h = 0.2f;
    bool usedComputerVision = true;
    const auto points = MaskGenerator::traceObjectOutline({}, box, &usedComputerVision);
    Z_REQUIRE(points.size() >= 3);
    Z_REQUIRE(!usedComputerVision);
    Z_REQUIRE(points.front().x >= 0.19f && points.front().x <= 0.21f);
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
    Z_REQUIRE(pixels[20 * 40 + 20] == 0);   // inside the rectangle is removed
    Z_REQUIRE(pixels[1 * 40 + 1] == 255);   // the rest of the frame stays selected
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
    Z_REQUIRE(add[leftOnly] == 255 && add[overlap] == 255 && add[rightOnly] == 255);
    const auto subtract = run(MaskMode::Subtract);
    Z_REQUIRE(subtract[leftOnly] == 255 && subtract[overlap] == 0 && subtract[rightOnly] == 0);
    const auto intersect = run(MaskMode::Intersect);
    Z_REQUIRE(intersect[leftOnly] == 0 && intersect[overlap] == 255 && intersect[rightOnly] == 0);
    const auto difference = run(MaskMode::Difference);
    Z_REQUIRE(difference[leftOnly] == 255 && difference[overlap] == 0 && difference[rightOnly] == 255);

    // Order matters for non-commutative modes: subtracting the left mask
    // from the right one keeps the right-only region instead.
    ClipMask first = right;
    ClipMask second = left;
    second.mode = MaskMode::Subtract;
    const auto reversed = MaskGenerator::renderMask(w, h, {first, second}, 0.0);
    Z_REQUIRE(reversed[rightOnly] == 255 && reversed[leftOnly] == 0);
}

void testInvertedAndDisabledMasks() {
    ClipMask mask = MaskGenerator::createRectangleMask("inverted");
    mask.feather = 0.0;
    mask.inverted = true;
    const auto pixels = MaskGenerator::renderMask(40, 40, {mask}, 0.0);
    Z_REQUIRE(pixels[20 * 40 + 20] == 0 && pixels[0] == 255);
    mask.enabled = false;
    Z_REQUIRE(MaskGenerator::renderMask(40, 40, {mask}, 0.0).empty());
    Z_REQUIRE(MaskGenerator::signature(40, 40, {mask}, 0.0) == 0);
}

void testOpenAndDegeneratePathsSelectNothing() {
    ClipMask open = MaskGenerator::createPolygonMask("open", MaskPath::rectanglePoints());
    open.feather = 0.0;
    open.closed = false;
    const auto pixels = MaskGenerator::renderMask(40, 40, {open}, 0.0);
    Z_REQUIRE(pixels.size() == 1600 && coverage(pixels) == 0);
    ClipMask line = MaskGenerator::createPolygonMask("line", {{0.2f, 0.2f}, {0.8f, 0.8f}});
    Z_REQUIRE(coverage(MaskGenerator::renderMask(40, 40, {line}, 0.0)) == 0);
    // An inverted empty mask selects everything.
    line.inverted = true;
    line.feather = 0.0;
    Z_REQUIRE(coverage(MaskGenerator::renderMask(40, 40, {line}, 0.0)) == 1600);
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
    Z_REQUIRE(std::abs(small - large) < 0.01);
    // Without scaling, a fixed pixel expansion would grow the small render far more.
    const auto unscaled = MaskGenerator::renderMask(320, 180, {mask}, 0.0);
    Z_REQUIRE(static_cast<double>(coverage(unscaled)) / (320.0 * 180.0) > small + 0.05);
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
    Z_REQUIRE(partial(soft) > partial(hard) * 4);
    Z_REQUIRE(soft[50 * 100 + 50] == 255);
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
    Z_REQUIRE(atStart[50 * 100 + 70] == 255 && atStart[50 * 100 + 10] == 0);
    Z_REQUIRE(atEnd[50 * 100 + 10] == 255 && atEnd[50 * 100 + 70] == 0);
    Z_REQUIRE(atMiddle[50 * 100 + 60] == 255 && atMiddle[50 * 100 + 70] == 0);
    Z_REQUIRE(MaskGenerator::signature(100, 100, {mask}, 0.0) != MaskGenerator::signature(100, 100, {mask}, 1.0));
}

void testSourceClipMasksAreSeparateFromEffectMasks() {
    ClipMask clipMask = MaskGenerator::createRectangleMask("clip");
    clipMask.maskSourceClip = true;
    clipMask.feather = 0.0;
    Z_REQUIRE(MaskGenerator::renderMask(20, 20, {clipMask}, 0.0).empty());
    const std::vector<ClipMask> masks = {clipMask};
    Z_REQUIRE(MaskGenerator::effectUses(masks, {{"clip", false}}).empty());
    const auto alpha = MaskGenerator::renderMask(20, 20, {clipMask}, 0.0, true);
    Z_REQUIRE(alpha.size() == 400 && alpha[10 * 20 + 10] == 255 && alpha[0] == 0);
}

void testConvertToPathMatchesParametricShape() {
    ClipMask rectangle = MaskGenerator::createRectangleMask("rect");
    rectangle.feather = 0.0;
    rectangle.rotation = 20.0;
    rectangle.posX = 0.45;
    const auto before = MaskGenerator::renderMask(120, 80, {rectangle}, 0.0);
    MaskGenerator::convertToPath(rectangle);
    Z_REQUIRE(rectangle.shapeType == MaskShapeType::Polygon && rectangle.points.size() == 4);
    const auto after = MaskGenerator::renderMask(120, 80, {rectangle}, 0.0);
    Z_REQUIRE(before == after);

    ClipMask ellipse = MaskGenerator::createEllipseMask("ellipse");
    ellipse.feather = 0.0;
    const size_t ellipseBefore = coverage(MaskGenerator::renderMask(200, 200, {ellipse}, 0.0));
    MaskGenerator::convertToPath(ellipse);
    Z_REQUIRE(ellipse.shapeType == MaskShapeType::Bezier);
    const size_t ellipseAfter = coverage(MaskGenerator::renderMask(200, 200, {ellipse}, 0.0));
    Z_REQUIRE(std::abs(static_cast<long>(ellipseBefore) - static_cast<long>(ellipseAfter)) < 60);
}

void testRasterSizeKeepsSourceAspect() {
    Z_REQUIRE(MaskGenerator::rasterSize(800, 600, 1920, 1080) == QSize(1067, 600));
    Z_REQUIRE(MaskGenerator::rasterSize(1920, 1080, 1920, 1080) == QSize(1920, 1080));
    Z_REQUIRE(MaskGenerator::rasterSize(640, 480, 0, 0) == QSize(640, 480));
}

void testExcludeMasksBlockEffectsAndPunchHoles() {
    ClipMask hole = MaskGenerator::createRectangleMask("hole");
    hole.feather = 0.0;
    hole.excludeRegion = true;
    // Effects off inside the mask: the effect runs everywhere except there.
    const auto blocked = MaskGenerator::renderMask(40, 40, {hole}, 0.0);
    const std::vector<ClipMask> holeOnly = {hole};
    Z_REQUIRE(MaskGenerator::renderSelection(40, 40, MaskGenerator::effectUses(holeOnly, {{"hole", true}}), 0.0) == blocked);
    Z_REQUIRE(blocked.size() == 1600 && blocked[20 * 40 + 20] == 0 && blocked[1 * 40 + 1] == 255);

    // Clip "remove inside" is the exact opposite of "cut out".
    hole.maskSourceClip = true;
    ClipMask keep = hole;
    keep.excludeRegion = false;
    const auto removed = MaskGenerator::renderMask(40, 40, {hole}, 0.0, true);
    const auto cutOut = MaskGenerator::renderMask(40, 40, {keep}, 0.0, true);
    for (size_t i = 0; i < removed.size(); ++i) Z_REQUIRE(removed[i] == 255 - cutOut[i]);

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
        Z_REQUIRE(ring[50 * 100 + 50] == 0);   // centre excluded
        Z_REQUIRE(ring[50 * 100 + 20] == 255); // inside the big mask
        Z_REQUIRE(ring[2 * 100 + 2] == 0);     // outside every mask
    }
    // Changing the setting changes the cached signature.
    Z_REQUIRE(MaskGenerator::signature(40, 40, {hole}, 0.0, true) !=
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
