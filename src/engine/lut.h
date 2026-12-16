#ifndef LUT_H
#define LUT_H

// 3D look-up tables in the .cube format (Adobe / Resolve), as Lumetri Color's
// Input LUT and Creative Look use them. Parsed here; GLWidget uploads them
// as 3D textures for effects that declare `// @lut` (Apply LUT).

#include <QByteArray>
#include <QString>

#include <string>
#include <vector>

namespace Lut {

struct Cube {
    std::string title;
    int size = 0;                     // entries per axis
    std::vector<float> rgb;           // size^3 triplets, red fastest, then green, then blue
    float domainMin[3] = {0.0f, 0.0f, 0.0f};
    float domainMax[3] = {1.0f, 1.0f, 1.0f};
    bool valid() const { return size >= 2 && rgb.size() == static_cast<size_t>(size) * size * size * 3; }
};

bool parseCube(const QByteArray& text, Cube& out, QString* error = nullptr);
bool loadCube(const QString& path, Cube& out, QString* error = nullptr);

// The table applied to one colour (trilinear, as the GPU samples it).
void apply(const Cube& cube, const float in[3], float out[3]);

} // namespace Lut

#endif // LUT_H
