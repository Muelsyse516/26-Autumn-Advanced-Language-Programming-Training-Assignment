#include "render/Handwriting.h"

#include <QHashFunctions>
#include <unordered_map>

#include <QDebug>
#include <QHash>
#include <QPainter>
#include <QtMath>
#include <cmath>

namespace Handwriting {
namespace {
struct Glyph {
    qreal width;
    const char *strokes;
};

// Each pair is one x/y control point on a 16 by 16 grid. Bars lift the pencil.
// Latin letters share a baseline at D, leaving room below it for descenders.
const QHash<QChar, Glyph> glyphs{
    {u'A', {.67, "1D 72 ED|4A CA"}},
    {u'B', {.62, "2D 22 82 D3 C6 67 27|27 87 D9 DA CD 2D"}},
    {u'C', {.64, "E4 B2 62 34 17 1A 4C 9D EB"}},
    {u'D', {.67, "2D 22 82 C4 E7 DA AC 2D"}},
    {u'E', {.58, "E2 22 2D ED|28 C7"}},
    {u'F', {.59, "2D 22 E2|28 C7"}},
    {u'G', {.70, "E4 B2 62 34 17 2B 6D BD EB E8 88"}},
    {u'H', {.67, "22 2D|E2 ED|28 E7"}},
    {u'I', {.35, "22 D2|82 7D|1D ED"}},
    {u'J', {.48, "52 E2 C2 CC 8D 4D 2B"}},
    {u'K', {.65, "22 2D|E2 28|68 ED"}},
    {u'L', {.56, "22 2D ED"}},
    {u'M', {.78, "1D 22 86 D2 ED"}},
    {u'N', {.69, "2D 22 DD E2"}},
    {u'O', {.70, "82 43 16 19 3C 8D CC EA E6 C3 82"}},
    {u'P', {.62, "2D 22 82 D3 E5 C7 68 28"}},
    {u'Q', {.71, "82 43 16 19 3C 8D CC EA E6 C3 82|9A EF"}},
    {u'R', {.65, "2D 22 82 D3 E5 C7 68 28|78 ED"}},
    {u'S', {.59, "D4 B2 62 33 25 47 A8 DA DB AD 5D 2B"}},
    {u'T', {.63, "12 E2|82 7D"}},
    {u'U', {.67, "22 29 3B 6D AD DB E8 E2"}},
    {u'V', {.66, "12 7D E2"}},
    {u'W', {.85, "12 4D 87 BD E2"}},
    {u'X', {.65, "22 ED|E2 1D"}},
    {u'Y', {.66, "12 78|E2 78 7D"}},
    {u'Z', {.60, "22 E2 2D ED"}},
    {u'a', {.52, "CB C7 87 47 29 2B 4D 8D CB|C6 CD ED"}},
    {u'b', {.52, "22 2C|28 67 A7 D8 DA BD 6D 2C"}},
    {u'c', {.49, "E8 A7 57 29 2B 5D AD EC"}},
    {u'd', {.53, "D2 CD|C8 97 57 29 2B 4D 8D CB"}},
    {u'e', {.50, "29 D9 C7 87 47 29 2B 5D AD EC"}},
    {u'f', {.39, "D3 A2 62 44 4D|18 E7"}},
    {u'g', {.53, "C8 97 57 29 2B 4C 8C CA D7 CD AF 5F 3E"}},
    {u'h', {.52, "22 2D|29 67 A7 C8 CD"}},
    {u'i', {.23, "74 75|67 6C 8D ED"}},
    {u'j', {.31, "C4 C5|B7 BD 9F 5F 2E"}},
    {u'k', {.49, "22 2D|D7 29|69 ED"}},
    {u'l', {.26, "62 6B 8D ED"}},
    {u'm', {.74, "27 2D|29 47 67 78 7D|79 A7 C7 D8 DD"}},
    {u'n', {.52, "27 2D|29 67 A7 C8 CD"}},
    {u'o', {.52, "87 47 29 2B 5D AD DB D9 B7 87"}},
    {u'p', {.53, "27 2F|29 67 A7 D8 DA BD 6D 2B"}},
    {u'q', {.53, "C8 97 57 29 2B 4D 8D CB|C7 CF"}},
    {u'r', {.39, "27 2D|29 67 A7 D8"}},
    {u's', {.48, "D8 A7 57 38 39 8A DB BC 8D 4D 2C"}},
    {u't', {.40, "64 6B 7D BD EB|17 E7"}},
    {u'u', {.52, "27 2B 4D 8D CB D7|D7 DD"}},
    {u'v', {.50, "17 7D E7"}},
    {u'w', {.68, "17 4D 79 AD E7"}},
    {u'x', {.50, "27 DD|D7 2D"}},
    {u'y', {.50, "17 7C D7|D7 AF 6F"}},
    {u'z', {.49, "27 D7 2D DD"}},
    {u'0', {.57, "82 43 26 2A 4C 8D BC DA D6 B3 82"}},
    {u'1', {.44, "24 83 8D|3D ED"}},
    {u'2', {.55, "24 52 A2 D4 C6 2D ED"}},
    {u'3', {.54, "23 82 C3 D5 A7 67 A7 DA DB BD 6D 2B"}},
    {u'4', {.56, "B2 19 E9|B2 BD"}},
    {u'5', {.55, "D2 42 37 77 B8 DA BC 7D 2C"}},
    {u'6', {.56, "C2 83 45 28 2B 5D AD DA C8 A7 67 28"}},
    {u'7', {.55, "12 E2 6D"}},
    {u'8', {.56, "87 43 62 A2 D3 C5 87 3A 2B 4D 8D CD DB BA 87"}},
    {u'9', {.56, "C7 88 48 26 24 52 A2 D4 DB 9D 5D"}},
    {u'←', {.80, "E8 18|65 18 6B"}},
    {u'→', {.80, "18 E8|95 E8 9B"}},
    {u'↑', {.75, "8D 83|46 83 C6"}},
    {u'↓', {.75, "83 8D|4A 8D CA"}},
    {u'/', {.46, "2D D2"}},
    {u'·', {.22, "78 89"}},
    {u'—', {.92, "18 E8"}},
    {u'…', {.86, "2C 3D|7C 8D|CC DD"}},
    {u'[', {.36, "D2 42 4D DD"}},
    {u']', {.36, "22 B2 BD 2D"}},
    {u'(', {.34, "D2 85 58 6B DD"}},
    {u')', {.34, "22 75 A8 9B 2D"}},
    {u'×', {.72, "34 CB|C4 3B"}},
    {u'✓', {.75, "27 6C E3"}},
    {u'○', {.75, "83 44 27 2A 4C 8D CC EA E7 C4 83"}},
    {u'⌂', {.80, "17 82 E7|47 4D CD C7"}},
    {u'♪', {.68, "8B 82 D4 E6|8B 6A 3B 2C 4D 7D 8B"}},

    // Hand-plotted Chinese centerlines in writing order, with room between radicals.
    {u'开', {.94, "32 D2|16 E6|52 57 4A 1E|A2 AE"}},
    {u'始', {.94, "41 34 2A 6D|14 63 57 4B 1D|A1 75 D5|C3 E6|78 7D|78 D8 DD|7D DD"}},
    {u'游', {.94, "11 32|14 35|28 1D|51 62|44 83|54 48 3C|56 86 7D 6D|A1 93 84|93 E3|95 D5 B7|B7 BB AE 9D|99 E9"}},
    {u'戏', {.94, "13 63 56 49 2C 1D|25 49 6C|76 E4|A1 A5 B9 CD EE ED|C1 D2|D7 B9 8C 6D"}},
    {u'继', {.94, "31 14 45|42 27 16 47|29 4A 1D|61 6E EE|A1 AD|82 93|D2 C4|85 E5|A5 98 7A|A6 B6 DA"}},
    {u'续', {.94, "31 14 45|42 27 16 47|29 4A 1D|82 E2|B1 B5|75 E5 D7|77 88|97 A8|89 E9|B7 BB 9D 7E|BB EE"}},
    {u'选', {.94, "21 42|16 36 29 1C 3D 7E EE|81 73 64|73 D3|B1 B6|66 E6|97 8A 6C|C7 CB DC EE EB"}},
    {u'择', {.94, "13 53|31 3D 2E|1D 18 59|62 D2 C4 96 68|73 95 C7 E8|78 D8|6A EA|A7 AE"}},
    {u'关', {.94, "41 62|B1 A3|33 D3|16 E6|82 87 6A 3D 1E|97 BD EE"}},
    {u'卡', {.94, "81 87|83 D3|17 E7|87 8E|89 BA DB"}},
    {u'退', {.94, "21 42|16 36 29 1C 3D 7E EE|61 6C|61 C1 C6|63 C3|66 C6|6C 9A|96 A9 CC|E8 A9"}},
    {u'出', {.94, "32 36 C6|C2 C6|81 8D|29 2D DD|D9 DD"}},
    {u'手', {.94, "C1 A2 63 33|34 C4|17 E7|81 8D 7E 5D"}},
    {u'账', {.94, "18 12 52 58|32 37 2B 1E|3A 5D|C1 84 73|65 E5|91 9D BD|A5 B9 DD EE"}},
    {u'教', {.94, "22 72|51 55|15 85|81 64 47 19|37 67 59|59 5D 4E 3D|2B 7A|B1 A4 86|A4 E4|D5 CB 8D 6E|A6 BB DE"}},
    {u'学', {.94, "31 52|71 82|C1 A3|24 16|24 D4 E4 D6|57 B7 88|88 8C 7E 6D|29 D9"}},
    {u'程', {.94, "61 42 23|14 64|41 4E|43 36 18|46 68|72 75|72 D2 D5|75 D5|67 E7|A7 AD|79 D9|6D ED"}},
    {u'返', {.94, "21 42|16 36 29 1C 3D 7E EE|D1 92 62 68 5B 4C|64 D4 C7 A9 7C|75 87 AA DC"}},
    {u'回', {.94, "22 2E|22 D2 DE|55 5A|55 A5 AA|5A AA|2D DD"}},
    {u'裁', {.94, "22 92|51 54|14 E4|32 35|46 28|77 59|3B 3E 6C|69 7B 9D|9A 7B|B1 B7 C9 EE ED|D1 E2|E6 C9 AD"}},
    {u'切', {.94, "14 65|31 39 4A 6A 68|72 E2 DD BE AD|A2 A7 9A 6E"}},
    {u'世', {.94, "14 E4|61 68 A8|A1 A8|31 3D DD"}},
    {u'界', {.94, "31 37|31 C1 C7|34 C4|81 87|37 C7|77 59 1B|97 B9 EB|5A 5D 4E|AA AE"}},
    {u'竖', {.94, "31 35|51 57|72 D2 C4 A6 77|83 A5 D7|78 89|39 D9|4A 5C|CA AC|1E EE"}},
    {u'井', {.94, "23 D3|17 E7|51 58 4B 2E|A1 AE"}},
    {u'升', {.94, "72 53 24|16 E6|52 58 4B 1E|A1 AE"}},
    {u'降', {.94, "12 62 44 55 57 39|18 1E|91 83 64|83 D3 B6 68|84 96 E8|88 D8|89 7B DB|B7 BE"}},
    {u'机', {.94, "13 63|31 3E|34 26 18|34 56|71 77 6B 5E|71 C1 C9 DD ED EB"}},
    {u'折', {.94, "13 63|31 3D 2E|1D 18 69|D1 B2 72|72 77 6B 5E|75 E5|B5 BE"}},
    {u'纸', {.94, "31 14 45|42 27 16 57|39 4A 1D|D1 B2 72|72 7E AB|76 E6|A2 A7 BB DE ED"}},
    {u'大', {.94, "16 E6|81 85 78 5B 2D 1E|87 AA CD EE"}},
    {u'楼', {.94, "13 53|31 3E|34 25 16|34 56|71 82|D1 C2|63 E3|A1 A7|A3 85 67|B4 E7|A7 89 7B BB DE|69 E9|C9 AB 8D 5E"}},
    {u'悬', {.94, "31 37|31 C1 C7|33 C3|35 C5|37 C7|17 E7|67 49 B9|A8 C9|2B 1D|5B 5D 7E CE CD|8A 9C|CB EC"}},
    {u'顶', {.94, "12 62|42 4C 2D 1C|71 E1|A1 94|75 7A|75 D5 DA|A6 A9 8C 6E|AB DE"}},
    {u'之', {.94, "61 83|34 C4 B6 58 49|59 7C AC DE EE"}},
    {u'重', {.94, "C1 92 42|13 E3|35 3A|35 C5 CA|37 C7|3A CA|82 8E|2C DC|1E EE"}},
    {u'终', {.94, "31 14 45|42 27 16 47|29 4A 1D|A1 83 64|83 D3 B6 98 69|84 B7 EA|88 A9|7B CE"}},
    {u'幕', {.94, "12 E2|51 53|B1 B3|34 37|34 C4 C7|35 C5|37 C7|18 E8|77 59 1B|97 BA EB|5A 5D|5A BA BD AD|8A 8E"}},
    {u'空', {.94, "71 92|23 15|23 D3 C5|64 46 27|A4 B6 D7|39 C9|89 8D|1D ED"}},
    {u'格', {.94, "13 63|31 3E|34 26 18|34 56|A1 83 63|83 D3 C5 A7 68|84 A6 E8|79 7D|79 D9 DD|7D DD"}},
    {u'抬', {.94, "13 53|31 3D 2E|1D 18 59|A1 92 65 D5|C3 E6|78 7D|78 D8 DD|7D DD"}},
    {u'底', {.94, "71 92|33 E3|33 39 2C 1E|D4 B5 65|65 6C 8B|67 E7|A5 B9 CD EE ED|8C AE"}},
    {u'刺', {.94, "13 A3|51 5E|25 29|25 85 89 79|58 3B 1D|58 7B 9D|B4 B9|E1 ED BE BD"}},
    {u'放', {.94, "31 52|13 73|43 47 3A 1E|45 65 5D 4E 3D|B1 94 75|94 E4|D5 CB 8D 6E|96 B9 DE"}},
    {u'收', {.94, "22 28 58|51 5E|A1 84 65|84 E4|D5 BB 8D 6E|86 A9 CE"}},
    {u'边', {.94, "21 42|16 36 29 1C 3D 7E EE|63 D3 CD AD|A1 A6 8A 5C"}},
    {u'拨', {.94, "13 53|31 3D 2E|1D 18 59|82 74 E4|B1 A5 88 6B 4D|D1 E2|87 D7 C9 BB 9D 6E|89 BB EE"}},
    {u'箱', {.94, "31 22 13|22 62|32 44|A1 92 84|92 E2|B2 C4|15 75|41 4E|45 28 19|46 68|85 8E|85 E5 EE|88 E8|8B EB|8E EE"}},
    {u'全', {.94, "81 53 16|81 B4 E6|36 C6|49 B9|86 8D|1D ED"}},
    {u'部', {.94, "31 42|13 83|24 36|64 56|17 87|29 2D|29 79 7D|2D 7D|A2 E2 C5 D7 D8 C9 B8|A2 AE"}},
    {u'通', {.94, "21 42|16 36 29 1C 3D 7E EE|61 D1 B3|82 A4|65 6C|65 E5 EC CC|68 E8|6A EA|A5 AC"}},
    {u'再', {.94, "12 E2|82 8B|34 3E|34 C4 CE BE|37 C7|19 E9"}},
    {u'玩', {.94, "13 53|16 56|33 3B|1C 5A|72 D2|65 E5|85 8A 6D 4E|B5 BC CD EE EB"}},
    {u'一', {.94, "17 87 E7"}},
    {u'次', {.94, "12 34|17 3A 1D|81 73 55|73 E3 D6|A4 99 7C 4E|99 BD EE"}},
    {u'主', {.94, "61 82|34 D4|48 C8|84 8D|1D ED"}},
    {u'页', {.94, "12 E2|82 64|34 3B|34 C4 CB|86 89 7B 4D 1E|9B BD DE"}},
    {u'完', {.94, "71 92|23 15|23 D3 C5|46 B6|18 E8|68 6A 4D 1E|A8 AD BE EE EC"}},
    {u'结', {.94, "31 14 45|42 27 16 47|29 4A 1D|63 E3|A1 A6|76 D6|79 7D|79 D9 DD|7D DD"}},
    {u'错', {.94, "31 23 14|23 63|25 55|17 67|37 3D 5B|72 D2|81 85|C1 C5|65 E5|77 7D|77 D7 DD|79 D9|7D DD"}},
    {u'尺', {.94, "32 39 2C 1E|32 D2 D6|36 D6|76 98 BB EE"}},
    {u'倒', {.94, "41 33 16|33 3E|51 B1|72 53 54 A4|94 B5|56 A6|76 7B|4C AB|C4 C9|E1 ED DD"}},
    {u'影', {.94, "21 25|21 A1 A5|23 A3|25 A5|54 66|16 B6|38 3A|38 98 9A|3A 9A|6A 6D 4E|4B 2D|8B AD|E2 D3 B5|E6 D7 B9|EA DC 9E"}},
    {u'双', {.94, "13 63 57 48 2B 1D|24 47 6B|83 E3 D7 B9 8D|85 98 BB EE"}},
    {u'四', {.94, "22 2D|22 D2 DD|52 56 48 38|A2 A7 C7|2D DD"}},
    {u'窗', {.94, "71 82|23 15|23 D3 C5|64 46|94 B6|38 3E|38 D8 DE|3E DE|87 68 49|68 B8 AA 6C|6A 9C"}},
    {u'转', {.94, "13 63|41 25 27 67|53 5E|1A 6A|82 D2|A1 96|75 E5|96 D8 AA|9A CC"}},
    {u'盘', {.94, "61 52|42 46 39|42 B2 B8 A9|63 84|16 E6|65 87|3A 3D|3A DA DD|6A 6D|AA AD|1D ED"}},
    {u'拖', {.94, "13 53|31 3D 2E|1D 18 59|91 83 65|83 E3|67 E6 D9 CA BA|A4 AA|75 7C 9D DD EE EC"}},
    {u'动', {.94, "23 63|16 76|46 2B 6A|59 7C|85 E5 DD BD AD|B1 B6 9B 6E"}},
    {u'右', {.94, "14 E4|71 65 49 1D|58 5D|58 C8 CD|5D CD"}},
    {u'合', {.94, "81 54 17|81 B4 E7|46 C6|49 4D|49 C9 CD|4D CD"}},
    {u'拼', {.94, "13 53|31 3D 2E|1D 18 59|81 93|D1 C3|74 D4|68 E8|94 99 8C 6E|C4 CE"}},
    {u'隙', {.94, "22 52 43 46 57 49|22 2E|A1 A5 95|83 75|C3 E5|77 7B|77 D7 DB|79 D9|7B DB|AC AE 9E|8C 6E|CC EE"}},
    {u'浮', {.94, "22 43|14 36|27 49 2D|D1 82|64 85|94 A5|D3 C5|67 D7 AE|A9 AE 8E|5B EB"}},
    {u'桥', {.94, "17 67|42 4E|47 1C|47 6A|D1 82|64 E4|A2 96 68|A4 B6 E8|89 8B 6E|C9 CE"}},
    {u'初', {.94, "31 42|14 64 47 1A|46 4E|66 48|47 69|83 E3 DD BE AD|B3 A7 9A 7E"}},
    {u'印', {.94, "61 42 23|23 2C 6A|27 67|83 D3 DA C9 B8|83 8E"}},
    {u'描', {.94, "14 54|31 3D 2E|19 57|63 E3|81 85|C1 C5|76 7D|76 D6 DD|79 D9|A6 AD|7D DD"}},
    {u'图', {.94, "22 2E|22 D2 DE|73 65 47|74 B4 97 59|65 87 B9|79 9A|7B 9C|2D DD"}},
    {u'盖', {.94, "41 63|B1 93|24 D4|36 C6|84 88|19 E9|3A 3D|3A CA CD|6A 6D|AA AD|1E EE"}},
    {u'住', {.94, "41 33 16|33 3E|91 A3|64 D4|78 C8|A4 AD|5D ED"}},
    {u'实', {.94, "71 92|23 15|23 D3 C5|55 76|47 68|29 D9|85 88 6B 2E|8A BE DE"}},
    {u'线', {.94, "31 14 45|42 27 16 47|29 4A 1D|65 D4|68 E7|91 96 AA CC EE ED|D9 B9 9C 6E|B1 D2"}},
    {u'样', {.94, "14 54|31 3E|34 27 19|35 57|81 93|D1 B3|64 E4|77 D7|6A EA|A4 AE"}},
    {u'板', {.94, "14 54|31 3E|34 27 19|35 57|D1 A2 72|72 78 6B 5E|76 D6 C9 A9 6D|87 A9 DE"}},
    {u'松', {.94, "14 54|31 3E|34 27 19|35 57|82 75 67|A2 C5 E7|A7 7B DB|C9 ED"}},
    {u'取', {.94, "12 72|22 2B|62 6E|25 65|28 68|1C 7A|84 D4 C8 A9 7D|86 A9 DE"}},
    {u'已', {.94, "32 D2 D7|37 D7|36 3C 5D DE EB"}},
    {u'把', {.94, "14 54|31 3D 2E|19 57|73 D3 D8|A3 A8|78 D8|73 7C 8D ED EB"}},
    {u'迹', {.94, "21 42|16 36 29 1C 3D 7E EE|91 A2|64 E4|94 9A 8B|B4 BC|76 69|C6 E9"}},
    {u'到', {.94, "12 92|52 26 96|74 97|29 89|56 5C|1D 9B|B4 B9|E1 ED BE BD"}},
    {u'虚', {.94, "81 84|82 D2|34 39 2C 1E|34 E4 D6|56 C6|74 77 98 C8|79 7D|A9 AD|5A 6C|DA BC|4D ED"}},
    {u'缺', {.94, "31 23 15|23 63|16 76|43 4C|28 2C 6C|68 6C|84 D4 D7|77 E7|A1 A6 99 7C 5E|A7 BB DE"}},
    {u'口', {.94, "33 3C|33 C3 CC|3C CC"}},
    {u'成', {.94, "34 D4|34 39 2C 1E|37 77 6B 5C|91 96 AA CC EE EC|D7 B9 8C 6E|B1 D2"}},
    {u'形', {.94, "13 93|17 97|43 48 3B 2D|73 7D|D2 B4 96|D6 B8 9A|DA BC 8E"}},
    {u'未', {.94, "34 C4|17 E7|81 8E|87 5A 1D|87 BA ED"}},
    {u'对', {.94, "13 63 57 49 1D|25 48 6B|75 E5|C1 CD AD|87 A9"}},
    {u'准', {.94, "22 44|2A 48|71 64 56|64 6E|A1 B3|64 E4|A4 AD|67 D7|6A DA|6D ED"}},
    {u'被', {.94, "31 42|14 64 47 1A|46 4E|66 48|47 69|73 D3 C6|73 78 6B 5E|A1 A7|77 D7 C9 A9 6D|88 A9 DE"}},
    {u'挡', {.94, "14 54|31 3D 2E|19 57|A1 A6|72 84|D2 B4|66 D6 DD|69 D9|6C DC"}},
    {u'走', {.94, "33 C3|81 86|16 E6|86 8C|89 C9|48 3B 1E|4A 7C AE EE"}},
    {u'跳', {.94, "12 16|12 52 56|16 56|36 3C|39 59|18 1C|1D 6B|92 98 8B 6E|64 86|6A 88|B1 B9 BD EE EC|D4 B6|B8 DA"}},
    {u'上', {.94, "72 7D|76 D6|1D ED"}},
    {u'体', {.94, "41 33 16|33 3E|55 E5|A1 AE|A5 88 5B|A5 C8 EB|7B CB"}},
    {u'前', {.94, "41 63|B1 93|14 E4|36 3E|36 76 7E 6D|39 79|3B 7B|A6 AB|D5 DD BD"}},
    {u'往', {.94, "41 23 15|54 37 19|37 3E|91 A3|64 D4|78 C8|A4 AD|5D ED"}},
    {u'点', {.94, "81 86|83 D3|36 3A|36 C6 CA|3A CA|3C 2E|6C 6E|9C AE|CC EE"}},
    {u'可', {.94, "12 E2|36 3B|36 86 8B|3B 8B|C2 CD AD"}},
    {u'改', {.94, "13 63 67|17 67|17 1C 3D 6C|A1 94 76|94 E4|D5 B9 8C 6E|96 B9 DE"}},
    {u'时', {.94, "23 2C|23 53 5C|27 57|2C 5C|75 E5|C1 CD AD|87 A9"}},
    {u'会', {.94, "81 54 17|81 B4 E7|46 C6|29 E9|79 4D CD|BA DD"}},
    {u'替', {.94, "13 63|15 75|41 44 37 19|45 68|83 D3|85 E5|B1 B4 A7 89|B5 D8|4A 4E|4A CA CE|4C CC|4E CE"}},
    {u'换', {.94, "14 54|31 3D 2E|19 57|91 83 64|82 C2 B5|75 79|75 D5 D9|A5 A7|6A EA|A7 9A 7C 5E|A9 CC EE"}},
    {u'原', {.94, "22 E2|32 38 2B 1E|92 84|54 59|54 C4 C9|56 C6|59 C9|99 9D 8E|7B 5D|BB DD"}},
    {u'进', {.94, "21 42|16 36 29 1C 3D 7E EE|64 D4|57 E7|82 88 7B|B2 BC"}},
    {u'入', {.94, "62 84 67 4A 1E|84 A8 CD EE"}},
    {u'第', {.94, "31 23 14|23 63|43 54|A1 93 84|93 E3|B3 C4|36 C6 C8|38 C8|38 2A DA CB BA|85 8E|8A 5C 2E"}},
    {u'置', {.94, "22 25|22 D2 D5|62 65|A2 A5|25 D5|27 E7|85 88|48 4D|48 C8 CD|4A CA|4B CB|1D ED"}},
    {u'痕', {.94, "71 82|23 E3|33 39 2C 1E|15 26|1A 38|65 C5 C9|67 C7|69 C9|65 6E 9C|D9 A9|89 BD EE"}},
    {u'廊', {.94, "71 82|23 E3|33 39 2C 1E|64 75|56 96 99|57 97|59 99|56 5E 8C|8A 9C|B5 E5 C8 DB DC C9|B5 BE"}},
    {u'靠', {.94, "41 33 24|33 D3|81 86|16 E6|47 49|47 C7 C9|49 C9|6A 6E|2B 6B|2C 6C|1E 6D|AA AE|AB EB|AC EC|AD ED"}},
    {u'翻', {.94, "71 42 23|24 35|83 74|16 86|52 58|56 28 19|56 88|29 2E|29 79 7E|59 5E|2B 7B|2E 7E|92 B2 BD AC|95 A6|99 A8|C2 E2 ED DC|C5 D6|C9 D8"}},
    {u'面', {.94, "12 E2|82 75|25 2E|25 D5 DE|55 5E|A5 AE|58 A8|5B AB|2E DE"}},
    {u'按', {.94, "14 54|31 3D 2E|19 57|A1 B2|73 65|73 E3 D5|95 88 7A BB DE|B6 B9 9C 6E|68 E8"}},
    {u'或', {.94, "14 E4|27 2B|27 67 6B|2B 6B|1E 7C|91 96 AA CC EE ED|D7 B9 8C 6E|B1 D2"}},
    {u'针', {.94, "41 24 16|34 74|27 67|19 69|47 4D 6B|87 E7|B1 BE"}},
    {u'左', {.94, "14 E4|71 65 49 1D|68 D8|98 9D|4D ED"}},
    {u'内', {.94, "24 2E|24 D4 DE CD|81 86 69 4C|86 A9 CC"}},
    {u'有', {.94, "14 E4|71 65 48 1B|57 5E|57 C7 CE BD|59 C9|5B CB"}},
    {u'物', {.94, "22 15|24 64|41 4E|1A 68|91 84 66|84 E4 DD BE AD|A4 98 7B|C4 B9 9D"}},
    {u'不', {.94, "13 E3|83 66 3A 1C|85 8E|96 BB DE"}},
    {u'清', {.94, "22 43|15 36|29 1D|63 D3|91 97|65 C5|57 E7|79 7E|79 C9 CE BD|7B CB|7C CC"}},
    {u'后', {.94, "C2 83 34|34 39 2C 1E|47 E7|5A 5E|5A DA DE|5E DE"}},
    {u'先', {.94, "42 34 26|34 C4|81 88|18 E8|68 5B 2E|98 9D AE EE EC"}},
    {u'小', {.94, "81 8D 7E 5D|55 48 2B|A5 CC"}},
    {u'人', {.94, "81 76 59 2D 1E|76 9A BD EE"}},
    {u'光', {.94, "81 85|32 54|D2 A4|16 E6|66 59 3C 1E|96 9C AD DD EC"}},
    {u'源', {.94, "21 42|15 36|29 1D|61 E1|61 68 4C 3E|A2 84|74 D4 DA|74 7A DA|76 D6|A9 AC 9E 8D|8B 6E|CB EE"}},
    {u'来', {.94, "24 D4|45 67|B5 A7|17 E7|81 8E|78 5B 2D 1D|98 BB ED"}},
    {u'音', {.94, "71 92|23 D3|44 56|B4 A6|17 E7|49 4E|49 C9 CE|4B CB|4E CE"}},
    {u'乐', {.94, "D1 A2 43|43 36 27 D7|82 8C 7E 5D|59 4B 2D 1D|A9 CE"}},
    {u'标', {.94, "14 64|41 4E|45 36 19|46 68|82 E2|75 E5|B5 BD AC 9C|88 6D|D8 EE"}},
    {u'题', {.94, "21 25|21 61 65|23 63|25 65|16 76|46 4C|49 79|38 2B 1E|2B 5D AE EE|91 E1|B1 A4|94 99|94 E4 E9|B6 BA 8C|BB DB"}},
    {u'暂', {.94, "12 72|41 33 24 74|16 76|51 58|E1 C2 92|92 96 7A|94 E4|C4 C8|4A 4E|4A CA CE|4C CC|4E CE"}},
    {u'停', {.94, "51 34 16|35 3E|91 A2|63 E3|75 77|75 D5 D7|77 D7|69 5B|69 E9 DB|7B DB|AB AD 9E 8D"}},
};

constexpr QStringView characters =
    u"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789←→↑↓/·—…[]()×✓○⌂♪ "
    u"开始游戏继续选择关卡退出手账教学程返回裁切世界竖井升降机折纸大楼悬顶之重终幕"
    u"空格抬底刺放收边拨箱全部通再玩一次主页完结错尺倒影双四窗转盘拖动右合拼"
    u"隙浮桥初印描图盖住实线样板松取已把迹到虚缺口成形未对准被挡走跳上体前往点可改时会替换原进入第置"
    u"痕廊靠翻面按或针左内有物不清后先小人光源来音乐标题暂停";

thread_local Audit *activeAudit = nullptr;

int coordinate(char digit)
{
    return digit <= '9' ? digit - '0' : digit - 'A' + 10;
}

qreal noise(quint32 seed)
{
    seed ^= seed >> 16;
    seed *= 0x7feb352du;
    seed ^= seed >> 15;
    seed *= 0x846ca68bu;
    return qreal((seed ^ (seed >> 16)) & 0xffffu) / 32767.5 - 1;
}

qreal length(const QPointF &vector)
{
    return std::hypot(vector.x(), vector.y());
}

QPointF normal(const QPointF &vector)
{
    return QPointF(-vector.y(), vector.x()) / qMax<qreal>(0.001, length(vector));
}

QPointF tangent(const QPointF &incoming, const QPointF &outgoing)
{
    // Catmull–Rom tangents relax at corners so hooks and folds still look intentional.
    const qreal cosine = QPointF::dotProduct(incoming, outgoing)
        / qMax<qreal>(0.001, length(incoming) * length(outgoing));
    return (incoming + outgoing) * (0.5 * qBound(0.0, (cosine - 0.05) / 0.75, 1.0));
}

QPolygonF sample(const QPolygonF &points, qreal width, quint32 seed)
{
    QPolygonF samples;
    for (qsizetype i = 1; i < points.size(); ++i) {
        const QPointF start = points[i - 1];
        const QPointF end = points[i];
        const QPointF direction = end - start;
        const QPointF before = i > 1 ? tangent(start - points[i - 2], direction) : direction;
        const QPointF after = i + 1 < points.size() ? tangent(direction, points[i + 1] - end) : direction;
        const int steps = qBound(2, qCeil(length(direction) / 1.5), 32);
        for (int step = 0; step < steps; ++step) {
            const qreal t = qreal(step) / steps;
            const qreal u = 1 - t;
            const QPointF curve = start + direction * (t * t * (3 - 2 * t))
                + before * (t * u * u) - after * (t * t * u);
            const qreal tooth = noise(seed + quint32(samples.size()) * 31u) * width * 0.15;
            samples.append(curve + normal(direction) * tooth);
        }
    }
    samples.append(points.last());
    return samples;
}

QPainterPath ribbon(const QPolygonF &points, qreal width, quint32 seed, bool dry)
{
    QPolygonF left;
    QPolygonF right;
    QPointF head;
    QPointF tail;
    for (qsizetype i = 0; i < points.size(); ++i) {
        const QPointF direction = points[qMin(i + 1, points.size() - 1)] - points[qMax<qsizetype>(0, i - 1)];
        const QPointF side = normal(direction);
        const qreal t = qreal(i) / (points.size() - 1);
        const qreal pressure = 0.61 + 0.35 * qSin(t * M_PI)
            + noise(seed + quint32(i) * 37u) * 0.12;
        const qreal radius = width * pressure * (dry ? 0.18 : 0.52);
        const QPointF center = points[i] + side * (dry ? width * 0.68 : 0);
        left.append(center + side * radius);
        right.append(center - side * radius);
        if (i == 0)
            head = center - direction * (1.42 * radius / qMax<qreal>(0.001, length(direction)));
        if (i + 1 == points.size())
            tail = center + direction * (1.42 * radius / qMax<qreal>(0.001, length(direction)));
    }
    QPainterPath ink(left.first());
    ink.setFillRule(Qt::WindingFill);
    for (qsizetype i = 1; i < left.size(); ++i)
        ink.lineTo(left[i]);
    ink.quadTo(tail, right.last());
    for (qsizetype i = right.size() - 2; i >= 0; --i)
        ink.lineTo(right[i]);
    ink.quadTo(head, left.first());
    ink.closeSubpath();
    return ink;
}

QVector<Stroke> makeGlyph(QChar ch, const Glyph &glyph, qreal height)
{
    QVector<Stroke> strokes;
    const qreal width = qBound(0.95, height * 0.062, 2.5);
    quint32 seed = ch.unicode() * 283u;
    const char *point = glyph.strokes;
    while (*point) {
        QPolygonF controls;
        while (*point && *point != '|') {
            if (*point == ' ') {
                ++point;
                continue;
            }
            controls.append({coordinate(point[0]) * glyph.width * height / 15,
                             coordinate(point[1]) * height / 15});
            point += 2;
        }
        const auto samples = sample(controls, width, seed);
        strokes.append({ribbon(samples, width, seed, false), 0.92 + 0.05 * noise(seed)});
        if (samples.size() > 5) {
            const qsizetype first = samples.size() / 5;
            const qsizetype count = qMax<qsizetype>(3, samples.size() / 3);
            strokes.append({ribbon(QPolygonF(samples.mid(first, count)), width, seed + 7, true), 0.21});
        }
        seed += 103;
        if (*point)
            ++point;
    }
    return strokes;
}

void transform(Layout &run, const QTransform &pose)
{
    run.inkBounds = {};
    for (auto &stroke : run.strokes) {
        stroke.ink = pose.map(stroke.ink);
        run.inkBounds = run.inkBounds.united(stroke.ink.boundingRect());
    }
}
}

Audit::Audit(const QPainter *painter) : m_painter(painter), m_previous(activeAudit)
{
    activeAudit = this;
}

Audit::~Audit()
{
    activeAudit = m_previous;
}

bool Audit::recording()
{
    return activeAudit != nullptr;
}

Layout fitCached(QStringView text, qreal height, const QRectF &area, Qt::Alignment alignment)
{
    struct Key {
        QString text;
        qreal height;
        QRectF area;
        Qt::Alignment alignment;

        bool operator==(const Key &other) const
        {
            return text == other.text && height == other.height && area.x() == other.area.x()
                && area.y() == other.area.y() && area.size() == other.area.size()
                && alignment == other.alignment;
        }
        size_t hash(size_t seed) const
        {
            return qHashMulti(seed, text, height, area.x(), area.y(), area.width(), area.height(), int(alignment));
        }
    };
    // Cap the many intermediate heading widths produced during a drag.
    struct KeyHash {
        size_t operator()(const Key &key) const { return key.hash(0); }
    };
    static thread_local std::unordered_map<Key, Layout, KeyHash> layouts;
    if (layouts.size() >= 256)
        layouts.clear();
    Key key{text.toString(), height, area, alignment};
    const auto it = layouts.find(key);
    if (it != layouts.end())
        return it->second;
    return layouts.emplace(std::move(key), fit(text, height, area, alignment)).first->second;
}

QStringView repertoire()
{
    return characters;
}

bool isSupported(QStringView text)
{
    for (const QChar ch : text) {
        if (ch != u' ' && !glyphs.contains(ch))
            return false;
    }
    return true;
}

Layout layout(QStringView text, qreal height, const QTransform &pose)
{
    Layout run;
    run.text = text.toString();
    if (!isSupported(text)) {
        qWarning().noquote() << "Unsupported handwriting text:" << text;
        return run;
    }
    if (height <= 0)
        return run;
    thread_local QHash<QPair<QChar, qreal>, QVector<Stroke>> cache;
    for (qsizetype index = 0; index < text.size(); ++index) {
        const QChar ch = text[index];
        if (ch == u' ') {
            run.advance += 0.42 * height;
            continue;
        }
        const auto &glyph = *glyphs.constFind(ch);
        auto cached = cache.constFind({ch, height});
        if (cached == cache.cend())
            cached = cache.insert({ch, height}, makeGlyph(ch, glyph, height));
        const qreal halfWidth = glyph.width * height / 2;
        const quint32 seed = ch.unicode() * 109u + quint32(index) * 271u;
        QTransform slant;
        slant.translate(run.advance + halfWidth, height / 2 + 0.9 * noise(seed + 19));
        slant.rotate(3.2 * noise(seed));
        slant.translate(-halfWidth, -height / 2);
        for (const auto &stroke : *cached)
            run.strokes.append({(slant * pose).map(stroke.ink), stroke.opacity});
        run.advance += height * (glyph.width + 0.055);
    }
    for (const auto &stroke : run.strokes)
        run.inkBounds = run.inkBounds.united(stroke.ink.boundingRect());
    return run;
}

Layout fit(QStringView text, qreal height, const QRectF &area, Qt::Alignment alignment, const QTransform &pose)
{
    Layout run = layout(text, height);
    if (run.strokes.isEmpty() || area.isEmpty())
        return run;
    const QRectF ink = run.inkBounds;
    const qreal scaleX = qMin(1.0, area.width() / ink.width());
    const qreal scaleY = qMin(1.0, area.height() / ink.height());
    const qreal x = alignment.testFlag(Qt::AlignHCenter)
        ? area.center().x() - ink.width() * scaleX / 2 : area.left();
    const qreal y = area.center().y() - ink.height() * scaleY / 2;
    QTransform placement;
    placement.translate(x, y);
    placement.scale(scaleX, scaleY);
    placement.translate(-ink.left(), -ink.top());
    transform(run, placement * pose);
    run.advance *= scaleX;
    return run;
}

void draw(QPainter &painter, const Layout &run, const QColor &color)
{
    const bool recording = activeAudit && (!activeAudit->m_painter || activeAudit->m_painter == &painter);
    QRectF actualInk;
    for (const auto &stroke : run.strokes) {
        QColor graphite = color;
        graphite.setAlphaF(color.alphaF() * stroke.opacity);
        painter.fillPath(stroke.ink, graphite);
        if (recording)
            actualInk = actualInk.united(painter.worldTransform().map(stroke.ink).boundingRect());
    }
    if (recording)
        activeAudit->m_records.append({run.text, actualInk, run.strokes.size()});
}
}
