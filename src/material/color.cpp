#include "color.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>

// A port of Material Color Utilities' Rust crate (material-colors 0.4,
// matugen's): fused multiply-adds where it uses mul_add, and its HCT
// solver, so colours come out bit for bit the same.
#pragma clang fp contract(off)

namespace blx::material {
namespace {

constexpr double pi = std::numbers::pi;
constexpr std::array<double, 3> white_point{95.047, 100.0, 108.883};
constexpr double srgb_to_xyz[3][3] = {{0.41233895, 0.35762064, 0.18051042},
                                      {0.2126, 0.7152, 0.0722},
                                      {0.01932141, 0.11916382, 0.95034478}};
constexpr double xyz_to_srgb[3][3] = {{3.2413774792388685, -1.5376652402851851, -0.49885366846268053},
                                      {-0.9691452513005321, 1.8758853451067872, 0.04156585616912061},
                                      {0.05562093689691305, -0.20395524564742123, 1.0571799111220335}};
constexpr double scaled_discount_from_linrgb[3][3] = {
    {0.001200833568784504, 0.002389694492170889, 0.0002795742885861124},
    {0.0005891086651375999, 0.0029785502573438758, 0.0003270666104008398},
    {0.00010146692491640572, 0.0005364214359186694, 0.0032979401770712076}};
constexpr double linrgb_from_scaled_discount[3][3] = {{1373.2198709594231, -1100.4251190754821, -7.278681089101213},
                                                      {-271.815969077903, 559.6580465940733, -32.46047482791194},
                                                      {1.9622899599665666, -57.173814538844006, 308.7233197812385}};
constexpr std::array<double, 3> y_from_linrgb{0.2126, 0.7152, 0.0722};
constexpr std::array<double, 255> critical_planes{
0.015176349177441876,
0.045529047532325624,
0.07588174588720938,
0.10623444424209313,
0.13658714259697685,
0.16693984095186062,
0.19729253930674434,
0.2276452376616281,
0.2579979360165119,
0.28835063437139563,
0.3188300904430532,
0.350925934958123,
0.3848314933096426,
0.42057480301049466,
0.458183274052838,
0.4976837250274023,
0.5391024159806381,
0.5824650784040898,
0.6277969426914107,
0.6751227633498623,
0.7244668422128921,
0.775853049866786,
0.829304845476233,
0.8848452951698498,
0.942497089126609,
1.0022825574869039,
1.0642236851973577,
1.1283421258858297,
1.1946592148522128,
1.2631959812511864,
1.3339731595349034,
1.407011200216447,
1.4823302800086415,
1.5599503113873272,
1.6398909516233677,
1.7221716113234105,
1.8068114625156377,
1.8938294463134073,
1.9832442801866852,
2.075074464868551,
2.1693382909216234,
2.2660538449872063,
2.36523901573795,
2.4669114995532007,
2.5710888059345764,
2.6777882626779785,
2.7870270208169257,
2.898822059350997,
3.0131901897720907,
3.1301480604002863,
3.2497121605402226,
3.3718988244681087,
3.4967242352587946,
3.624204428461639,
3.754355295633311,
3.887192587735158,
4.022731918402185,
4.160988767090289,
4.301978482107941,
4.445716283538092,
4.592217266055746,
4.741496401646282,
4.893568542229298,
5.048448422192488,
5.20615066083972,
5.3666897647573375,
5.5300801301023865,
5.696336044816294,
5.865471690767354,
6.037501145825082,
6.212438385869475,
6.390297286737924,
6.571091626112461,
6.7548350853498045,
6.941541251256611,
7.131223617812143,
7.323895587840543,
7.5195704746346665,
7.7182615035334345,
7.919981813454504,
8.124744458384042,
8.332562408825165,
8.543448553206703,
8.757415699253682,
8.974476575321063,
9.194643831691977,
9.417930041841839,
9.644347703669503,
9.873909240696694,
10.106627003236781,
10.342513269534024,
10.58158024687427,
10.8238400726681,
11.069304815507364,
11.317986476196008,
11.569896988756009,
11.825048221409341,
12.083451977536606,
12.345119996613247,
12.610063955123938,
12.878295467455942,
13.149826086772048,
13.42466730586372,
13.702830557985108,
13.984327217668513,
14.269168601521828,
14.55736596900856,
14.848930523210871,
15.143873411576273,
15.44220572664832,
15.743938506781891,
16.04908273684337,
16.35764934889634,
16.66964922287304,
16.985093187232053,
17.30399201960269,
17.62635644741625,
17.95219714852476,
18.281524751807332,
18.614349837764564,
18.95068293910138,
19.290534541298456,
19.633915083172692,
19.98083495742689,
20.331304511189067,
20.685334046541502,
21.042933821039977,
21.404114048223256,
21.76888489811322,
22.137256497705877,
22.50923893145328,
22.884842241736916,
23.264076429332462,
23.6469514538663,
24.033477234264016,
24.42366364919083,
24.817520537484558,
25.21505769858089,
25.61628489293138,
26.021211842414342,
26.429848230738664,
26.842203703840827,
27.258287870275353,
27.678110301598522,
28.10168053274597,
28.529008062403893,
28.96010235337422,
29.39497283293396,
29.83362889318845,
30.276079891419332,
30.722335150426627,
31.172403958865512,
31.62629557157785,
32.08401920991837,
32.54558406207592,
33.010999283389665,
33.4802739966603,
33.953417292456834,
34.430438229418264,
34.911345834551085,
35.39614910352207,
35.88485700094671,
36.37747846067349,
36.87402238606382,
37.37449765026789,
37.87891309649659,
38.38727753828926,
38.89959975977785,
39.41588851594697,
39.93615253289054,
40.460400508064545,
40.98864111053629,
41.520882981230194,
42.05713473317016,
42.597404951718396,
43.141702194811224,
43.6900349931913,
44.24241185063697,
44.798841244188324,
45.35933162437017,
45.92389141541209,
46.49252901546552,
47.065252796817916,
47.64207110610409,
48.22299226451468,
48.808024568002054,
49.3971762874833,
49.9904556690408,
50.587870934119984,
51.189430279724725,
51.79514187861014,
52.40501387947288,
53.0190544071392,
53.637271562750364,
54.259673423945976,
54.88626804504493,
55.517063457223934,
56.15206766869424,
56.79128866487574,
57.43473440856916,
58.08241284012621,
58.734331877617365,
59.39049941699807,
60.05092333227251,
60.715611475655585,
61.38457167773311,
62.057811747619894,
62.7353394731159,
63.417162620860914,
64.10328893648692,
64.79372614476921,
65.48848194977529,
66.18756403501224,
66.89098006357258,
67.59873767827808,
68.31084450182222,
69.02730813691093,
69.74813616640164,
70.47333615344107,
71.20291564160104,
71.93688215501312,
72.67524319850172,
73.41800625771542,
74.16517879925733,
74.9167682708136,
75.67278210128072,
76.43322770089146,
77.1981124613393,
77.96744375590167,
78.74122893956174,
79.51947534912904,
80.30219030335869,
81.08938110306934,
81.88105503125999,
82.67721935322541,
83.4778813166706,
84.28304815182372,
85.09272707154808,
85.90692527145302,
86.72564993000343,
87.54890820862819,
88.3767072518277,
89.2090541872801,
90.04595612594655,
90.88742016217518,
91.73345337380438,
92.58406282226491,
93.43925555268066,
94.29903859396902,
95.16341895893969,
96.03240364439274,
96.9059996312159,
97.78421388448044,
98.6670533535366,
99.55452497210776};

double to_radians(double degrees) { return degrees * (pi / 180.0); }
double to_degrees(double radians) { return radians * (180.0 / pi); }

std::array<double, 3> multiply(const std::array<double, 3>& row, const double (&m)[3][3]) {
  return {std::fma(row[2], m[0][2], std::fma(row[0], m[0][0], row[1] * m[0][1])),
          std::fma(row[2], m[1][2], std::fma(row[0], m[1][0], row[1] * m[1][1])),
          std::fma(row[2], m[2][2], std::fma(row[0], m[2][0], row[1] * m[2][1]))};
}

double lab_f(double t) {
  constexpr double e = 216.0 / 24389.0;
  constexpr double kappa = 24389.0 / 27.0;
  return t > e ? std::cbrt(t) : std::fma(kappa, t, 16.0) / 116.0;
}

double lab_inv_f(double ft) {
  constexpr double e = 216.0 / 24389.0;
  constexpr double kappa = 24389.0 / 27.0;
  const double cube = ft * ft * ft;
  return cube > e ? cube : std::fma(116.0, ft, -16.0) / kappa;
}

double signum(double value) { return value < 0 ? -1 : value == 0 ? 0 : 1; }

Argb argb_from_linear(const std::array<double, 3>& linear) {
  return argb_from_rgb(delinearized(linear[0]), delinearized(linear[1]), delinearized(linear[2]));
}

}  // namespace

double linearized(int component) {
  const double normalized = component / 255.0;
  return normalized <= 0.040449936 ? normalized / 12.92 * 100.0 : std::pow((normalized + 0.055) / 1.055, 2.4) * 100.0;
}

int delinearized(double component) {
  const double normalized = component / 100.0;
  const double value = normalized <= 0.0031308 ? normalized * 12.92 : std::fma(1.055, std::pow(normalized, 1.0 / 2.4), -0.055);
  const double scaled = std::round(value * 255.0);
  // Rust's saturating `as u8`.
  return std::isnan(scaled) ? 0 : static_cast<int>(std::clamp(scaled, 0.0, 255.0));
}

Argb argb_from_rgb(int red, int green, int blue) {
  return 0xff000000U | (static_cast<Argb>(red & 255) << 16) | (static_cast<Argb>(green & 255) << 8) |
         static_cast<Argb>(blue & 255);
}

std::array<double, 3> xyz_from_argb(Argb argb) {
  return multiply({linearized(static_cast<int>((argb >> 16) & 255)), linearized(static_cast<int>((argb >> 8) & 255)),
                   linearized(static_cast<int>(argb & 255))},
                  srgb_to_xyz);
}

std::array<double, 3> lab_from_argb(Argb argb) {
  const auto xyz = xyz_from_argb(argb);
  const double fx = lab_f(xyz[0] / white_point[0]);
  const double fy = lab_f(xyz[1] / white_point[1]);
  const double fz = lab_f(xyz[2] / white_point[2]);
  return {std::fma(116.0, fy, -16.0), 500.0 * (fx - fy), 200.0 * (fy - fz)};
}

Argb argb_from_lab(double l, double a, double b) {
  const double fy = (l + 16.0) / 116.0;
  const double fx = a / 500.0 + fy;
  const double fz = fy - b / 200.0;
  const std::array<double, 3> xyz{lab_inv_f(fx) * white_point[0], lab_inv_f(fy) * white_point[1], lab_inv_f(fz) * white_point[2]};
  return argb_from_linear(multiply(xyz, xyz_to_srgb));
}

double lstar_from_y(double y) { return std::fma(lab_f(y / 100.0), 116.0, -16.0); }
double y_from_lstar(double lstar) { return 100.0 * lab_inv_f((lstar + 16.0) / 116.0); }
double lstar_from_argb(Argb argb) { return std::fma(116.0, lab_f(xyz_from_argb(argb)[1] / 100.0), -16.0); }

Argb argb_from_lstar(double lstar) {
  const int component = delinearized(y_from_lstar(lstar));
  return argb_from_rgb(component, component, component);
}

double sanitize_degrees(double degrees) { return degrees < 0 ? degrees + 360.0 : std::fmod(degrees, 360.0); }

double difference_degrees(double a, double b) { return 180.0 - std::abs(std::abs(a - b) - 180.0); }

double rotation_direction(double from, double to) { return sanitize_degrees(to - from) <= 180 ? 1 : -1; }

const ViewingConditions& ViewingConditions::standard() {
  static const ViewingConditions conditions = [] {
    const double adapting_luminance = 200.0 / pi * y_from_lstar(50.0) / 100.0;
    const double background_lstar = 50.0;
    const double surround = 2.0;
    const auto& xyz = white_point;
    const double r_w = std::fma(xyz[2], -0.051461, std::fma(xyz[0], 0.401288, xyz[1] * 0.650173));
    const double g_w = std::fma(xyz[2], 0.045854, std::fma(xyz[0], -0.250268, xyz[1] * 1.204414));
    const double b_w = std::fma(xyz[2], 0.953127, std::fma(xyz[0], -0.002079, xyz[1] * 0.048952));
    const double f = 0.8 + surround / 10.0;
    const auto lerp = [](double a, double b, double t) { return (1.0 - t) * a + t * b; };
    const double c = f >= 0.9 ? lerp(0.59, 0.69, (f - 0.9) * 10.0) : lerp(0.525, 0.59, (f - 0.8) * 10.0);
    double d = f * std::fma(1.0 / 3.6, -std::exp((-adapting_luminance - 42.0) / 92.0), 1.0);
    d = std::clamp(d, 0.0, 1.0);
    const std::array<double, 3> rgb_d{std::fma(d, 100.0 / r_w, 1.0) - d, std::fma(d, 100.0 / g_w, 1.0) - d,
                                      std::fma(d, 100.0 / b_w, 1.0) - d};
    const double k = 1.0 / std::fma(5.0, adapting_luminance, 1.0);
    const double k4 = k * k * k * k;
    const double k4f = 1.0 - k4;
    const double fl = std::fma(k4, adapting_luminance, 0.1 * k4f * k4f * std::cbrt(5.0 * adapting_luminance));
    const double n = y_from_lstar(background_lstar) / white_point[1];
    const double z = 1.48 + std::sqrt(n);
    const double nbb = 0.725 / std::pow(n, 0.2);
    const std::array<double, 3> white{r_w, g_w, b_w};
    std::array<double, 3> rgb_a{};
    for (std::size_t i = 0; i < 3; ++i) {
      const double factor = std::pow(fl * rgb_d[i] * white[i] / 100.0, 0.42);
      rgb_a[i] = (400.0 * factor) / (factor + 27.13);
    }
    const double aw = (std::fma(40.0, rgb_a[0], 20.0 * rgb_a[1]) + rgb_a[2]) / 20.0 * nbb;
    return ViewingConditions{n, aw, nbb, nbb, c, f, fl, std::pow(fl, 0.25), z, rgb_d};
  }();
  return conditions;
}

Cam16 Cam16::from_argb(Argb argb) { return from_xyz(xyz_from_argb(argb)); }

Cam16 Cam16::from_xyz(const std::array<double, 3>& xyz) {
  const ViewingConditions& vc = ViewingConditions::standard();
  const double x = xyz[0], y = xyz[1], z = xyz[2];
  const double r_c = std::fma(0.051461, -z, std::fma(0.401288, x, 0.650173 * y));
  const double g_c = std::fma(0.045854, z, std::fma(-0.250268, x, 1.204414 * y));
  const double b_c = std::fma(0.953127, z, std::fma(-0.002079, x, 0.048952 * y));
  const double r_d = vc.rgb_d[0] * r_c;
  const double g_d = vc.rgb_d[1] * g_c;
  const double b_d = vc.rgb_d[2] * b_c;
  const double r_af = std::pow(vc.fl * std::abs(r_d) / 100.0, 0.42);
  const double g_af = std::pow(vc.fl * std::abs(g_d) / 100.0, 0.42);
  const double b_af = std::pow(vc.fl * std::abs(b_d) / 100.0, 0.42);
  const double r_a = signum(r_d) * 400.0 * r_af / (r_af + 27.13);
  const double g_a = signum(g_d) * 400.0 * g_af / (g_af + 27.13);
  const double b_a = signum(b_d) * 400.0 * b_af / (b_af + 27.13);
  const double a = (std::fma(11.0, r_a, -12.0 * g_a) + b_a) / 11.0;
  const double b = std::fma(2.0, -b_a, r_a + g_a) / 9.0;
  const double u = std::fma(21.0, b_a, std::fma(20.0, r_a, 20.0 * g_a)) / 20.0;
  const double p2 = (std::fma(40.0, r_a, 20.0 * g_a) + b_a) / 20.0;
  const double degrees = to_degrees(std::atan2(b, a));
  const double hue = degrees < 0 ? degrees + 360.0 : degrees >= 360.0 ? degrees - 360.0 : degrees;
  const double ac = p2 * vc.nbb;
  const double j = 100.0 * std::pow(ac / vc.aw, vc.c * vc.z);
  const double hue_prime = hue < 20.14 ? hue + 360.0 : hue;
  const double e_hue = (1.0 / 4.0) * (std::cos(to_radians(hue_prime) + 2.0) + 3.8);
  const double p1 = 50000.0 / 13.0 * e_hue * vc.nc * vc.ncb;
  const double t = p1 * std::hypot(a, b) / (u + 0.305);
  const double alpha = std::pow(t, 0.9) * std::pow(1.64 - std::pow(0.29, vc.n), 0.73);
  return Cam16{hue, alpha * std::sqrt(j / 100.0), j};
}

// HCT solver: Newton's method on CAM16 J for an exact answer, else the
// sRGB cube's edge at that luminance, bisected towards the hue.
namespace {

double sanitize_radians(double angle) { return std::fmod(std::fma(pi, 8.0, angle), pi * 2.0); }

double true_delinearized(double component) {
  const double normalized = component / 100.0;
  const double value = normalized <= 0.0031308 ? normalized * 12.92 : std::fma(1.055, std::pow(normalized, 1.0 / 2.4), -0.055);
  return value * 255.0;
}

double chromatic_adaptation(double component) {
  const double af = std::pow(std::abs(component), 0.42);
  return signum(component) * 400.0 * af / (af + 27.13);
}

double hue_of(const std::array<double, 3>& linrgb) {
  const auto scaled = multiply(linrgb, scaled_discount_from_linrgb);
  const double r_a = chromatic_adaptation(scaled[0]);
  const double g_a = chromatic_adaptation(scaled[1]);
  const double b_a = chromatic_adaptation(scaled[2]);
  const double a = (std::fma(11.0, r_a, -12.0 * g_a) + b_a) / 11.0;
  const double b = std::fma(2.0, -b_a, r_a + g_a) / 9.0;
  return std::atan2(b, a);
}

bool cyclic(double a, double b, double c) { return sanitize_radians(b - a) < sanitize_radians(c - a); }

std::array<double, 3> lerp_point(const std::array<double, 3>& s, double t, const std::array<double, 3>& e) {
  return {std::fma(e[0] - s[0], t, s[0]), std::fma(e[1] - s[1], t, s[1]), std::fma(e[2] - s[2], t, s[2])};
}

std::array<double, 3> set_coordinate(const std::array<double, 3>& source, double coordinate,
                                     const std::array<double, 3>& target, std::size_t axis) {
  return lerp_point(source, (coordinate - source[axis]) / (target[axis] - source[axis]), target);
}

bool bounded(double x) { return x >= 0.0 && x <= 100.0; }

std::array<double, 3> nth_vertex(double y, int n) {
  const double kr = y_from_linrgb[0], kg = y_from_linrgb[1], kb = y_from_linrgb[2];
  const double coord_a = n % 4 <= 1 ? 0.0 : 100.0;
  const double coord_b = n % 2 == 0 ? 0.0 : 100.0;
  if (n < 4) {
    const double g = coord_a, b = coord_b;
    const double r = std::fma(b, -kb, std::fma(g, -kg, y)) / kr;
    return bounded(r) ? std::array<double, 3>{r, g, b} : std::array<double, 3>{-1, -1, -1};
  }
  if (n < 8) {
    const double b = coord_a, r = coord_b;
    const double g = std::fma(b, -kb, std::fma(r, -kr, y)) / kg;
    return bounded(g) ? std::array<double, 3>{r, g, b} : std::array<double, 3>{-1, -1, -1};
  }
  const double r = coord_a, g = coord_b;
  const double b = std::fma(g, -kg, std::fma(r, -kr, y)) / kb;
  return bounded(b) ? std::array<double, 3>{r, g, b} : std::array<double, 3>{-1, -1, -1};
}

std::array<std::array<double, 3>, 2> bisect_to_segment(double y, double target_hue) {
  std::array<double, 3> left{-1, -1, -1}, right = left;
  double left_hue = 0, right_hue = 0;
  bool initialized = false, uncut = true;
  for (int n = 0; n < 12; ++n) {
    const auto mid = nth_vertex(y, n);
    if (mid[0] < 0) continue;
    const double mid_hue = hue_of(mid);
    if (!initialized) {
      left = right = mid;
      left_hue = right_hue = mid_hue;
      initialized = true;
      continue;
    }
    if (uncut || cyclic(left_hue, mid_hue, right_hue)) {
      uncut = false;
      if (cyclic(left_hue, target_hue, mid_hue)) {
        right = mid;
        right_hue = mid_hue;
      } else {
        left = mid;
        left_hue = mid_hue;
      }
    }
  }
  return {left, right};
}

std::array<double, 3> bisect_to_limit(double y, double target_hue) {
  auto [left, right] = bisect_to_segment(y, target_hue);
  double left_hue = hue_of(left);
  for (std::size_t axis = 0; axis < 3; ++axis) {
    if (std::abs(left[axis] - right[axis]) <= std::numeric_limits<double>::epsilon()) continue;
    int l_plane = 0, r_plane = 0;
    if (left[axis] < right[axis]) {
      l_plane = static_cast<int>(std::floor(true_delinearized(left[axis]) - 0.5));
      r_plane = static_cast<int>(std::ceil(true_delinearized(right[axis]) - 0.5));
    } else {
      l_plane = static_cast<int>(std::ceil(true_delinearized(left[axis]) - 0.5));
      r_plane = static_cast<int>(std::floor(true_delinearized(right[axis]) - 0.5));
    }
    for (int i = 0; i < 8; ++i) {
      if (std::abs(r_plane - l_plane) <= 1) break;
      const int m_plane = static_cast<int>(std::floor((static_cast<double>(l_plane) + static_cast<double>(r_plane)) / 2.0));
      const auto mid = set_coordinate(left, critical_planes[static_cast<std::size_t>(m_plane)], right, axis);
      const double mid_hue = hue_of(mid);
      if (cyclic(left_hue, target_hue, mid_hue)) {
        right = mid;
        r_plane = m_plane;
      } else {
        left = mid;
        left_hue = mid_hue;
        l_plane = m_plane;
      }
    }
  }
  return {(left[0] + right[0]) / 2.0, (left[1] + right[1]) / 2.0, (left[2] + right[2]) / 2.0};
}

double inverse_chromatic_adaptation(double adapted) {
  const double magnitude = std::abs(adapted);
  const double base = std::max(0.0, 27.13 * magnitude / (400.0 - magnitude));
  return signum(adapted) * std::pow(base, 1.0 / 0.42);
}

// 0 when there's no exact answer.
Argb find_by_j(double hue_radians, double chroma, double y) {
  double j = std::sqrt(y) * 11.0;
  const ViewingConditions& vc = ViewingConditions::standard();
  const double t_inner = 1.0 / std::pow(1.64 - std::pow(0.29, vc.n), 0.73);
  const double e_hue = 0.25 * (std::cos(hue_radians + 2.0) + 3.8);
  const double p1 = e_hue * (50000.0 / 13.0) * vc.nc * vc.ncb;
  const double h_sin = std::sin(hue_radians);
  const double h_cos = std::cos(hue_radians);
  for (int round = 0; round < 5; ++round) {
    const double j_normalized = j / 100.0;
    const double alpha = chroma == 0.0 || j == 0.0 ? 0.0 : chroma / std::sqrt(j_normalized);
    const double t = std::pow(alpha * t_inner, 1.0 / 0.9);
    const double ac = vc.aw * std::pow(j_normalized, 1.0 / vc.c / vc.z);
    const double p2 = ac / vc.nbb;
    const double gamma = 23.0 * (p2 + 0.305) * t / std::fma(108.0 * t, h_sin, std::fma(23.0, p1, 11.0 * t * h_cos));
    const double a = gamma * h_cos;
    const double b = gamma * h_sin;
    const double r_a = std::fma(288.0, b, std::fma(460.0, p2, 451.0 * a)) / 1403.0;
    const double g_a = std::fma(261.0, -b, std::fma(460.0, p2, -891.0 * a)) / 1403.0;
    const double b_a = std::fma(6300.0, -b, std::fma(460.0, p2, -220.0 * a)) / 1403.0;
    const auto linrgb = multiply({inverse_chromatic_adaptation(r_a), inverse_chromatic_adaptation(g_a),
                                  inverse_chromatic_adaptation(b_a)},
                                 linrgb_from_scaled_discount);
    if (linrgb[0] < 0.0 || linrgb[1] < 0.0 || linrgb[2] < 0.0) return 0;
    const double fnj = std::fma(y_from_linrgb[2], linrgb[2], std::fma(y_from_linrgb[0], linrgb[0], y_from_linrgb[1] * linrgb[1]));
    if (fnj <= 0.0) return 0;
    if (round == 4 || std::abs(fnj - y) < 0.002) {
      if (linrgb[0] > 100.01 || linrgb[1] > 100.01 || linrgb[2] > 100.01) return 0;
      return argb_from_linear(linrgb);
    }
    j = j - (fnj - y) * j / (2.0 * fnj);
  }
  return 0;
}

}  // namespace

Argb solve(double hue, double chroma, double tone) {
  if (chroma < 0.0001 || tone < 0.0001 || tone > 99.9999) return argb_from_lstar(tone);
  const double hue_radians = to_radians(sanitize_degrees(hue));
  const double y = y_from_lstar(tone);
  if (const Argb exact = find_by_j(hue_radians, chroma, y); exact != 0) return exact;
  return argb_from_linear(bisect_to_limit(y, hue_radians));
}

Hct Hct::from(double hue, double chroma, double tone) { return from_argb(solve(hue, chroma, tone)); }

Hct Hct::from_argb(Argb argb) {
  const Cam16 cam = Cam16::from_argb(argb);
  Hct hct;
  hct.hue_ = cam.hue;
  hct.chroma_ = cam.chroma;
  hct.tone_ = lstar_from_argb(argb);
  hct.argb_ = argb;
  return hct;
}

namespace contrast {

namespace {
double ratio_of_ys(double y1, double y2) {
  const double lighter_y = y1 > y2 ? y1 : y2;
  const double darker_y = std::abs(lighter_y - y2) < std::numeric_limits<double>::epsilon() ? y1 : y2;
  return (lighter_y + 5.0) / (darker_y + 5.0);
}
}  // namespace

double ratio_of_tones(double a, double b) {
  return ratio_of_ys(y_from_lstar(std::clamp(a, 0.0, 100.0)), y_from_lstar(std::clamp(b, 0.0, 100.0)));
}

double lighter(double tone, double ratio) {
  if (tone < 0.0 || tone > 100.0) return -1;
  const double dark_y = y_from_lstar(tone);
  const double light_y = std::fma(ratio, dark_y + 5.0, -5.0);
  const double real = ratio_of_ys(light_y, dark_y);
  if (real < ratio && std::abs(real - ratio) > 0.04) return -1;
  const double value = lstar_from_y(light_y) + 0.4;
  return value < 0.0 || value > 100.0 ? -1 : value;
}

double darker(double tone, double ratio) {
  if (tone < 0.0 || tone > 100.0) return -1;
  const double light_y = y_from_lstar(tone);
  const double dark_y = ((light_y + 5.0) / ratio) - 5.0;
  const double real = ratio_of_ys(light_y, dark_y);
  if (real < ratio && std::abs(real - ratio) > 0.04) return -1;
  const double value = lstar_from_y(dark_y) - 0.4;
  return value < 0.0 || value > 100.0 ? -1 : value;
}

double lighter_unsafe(double tone, double ratio) {
  const double safe = lighter(tone, ratio);
  return safe < 0 ? 100 : safe;
}

double darker_unsafe(double tone, double ratio) {
  const double safe = darker(tone, ratio);
  return safe < 0 ? 0 : safe;
}

}  // namespace contrast

Argb TonalPalette::tone(double tone) const {
  const long long key = std::llround(tone * 1e6);
  if (const auto found = cache_.find(key); found != cache_.end()) return found->second;
  return cache_[key] = solve(hue_, chroma_, tone);
}

Hct fix_if_disliked(const Hct& hct) {
  const double hue = std::round(hct.hue());
  const bool disliked = hue >= 90.0 && hue <= 111.0 && std::round(hct.chroma()) > 16.0 && std::round(hct.tone()) < 65.0;
  return disliked ? Hct::from(hct.hue(), hct.chroma(), 70.0) : hct;
}

namespace {

// Warmth by the Lab hue and chroma: warm near orange, cool near blue.
double raw_temperature(const Hct& hct) {
  const auto lab = lab_from_argb(hct.argb());
  const double hue = sanitize_degrees(to_degrees(std::atan2(lab[2], lab[1])));
  const double chroma = std::hypot(lab[1], lab[2]);
  return std::fma(0.02 * std::pow(chroma, 1.07), std::cos(to_radians(sanitize_degrees(hue - 50.0))), -0.5);
}

// The input's chroma and tone at every whole hue, and the coldest and
// warmest of those and the input (a stable sort's first and last).
struct Temperatures {
  std::vector<Hct> by_hue;
  Hct coldest;
  Hct warmest;
  double coldest_temperature = 0;
  double warmest_temperature = 0;

  explicit Temperatures(const Hct& input) {
    by_hue.reserve(361);
    for (int hue = 0; hue <= 360; ++hue) by_hue.push_back(Hct::from(hue, input.chroma(), input.tone()));
    std::vector<Hct> all = by_hue;
    all.push_back(input);
    coldest = warmest = all[0];
    coldest_temperature = warmest_temperature = raw_temperature(all[0]);
    for (const Hct& hct : all) {
      const double t = raw_temperature(hct);
      if (t < coldest_temperature) {
        coldest_temperature = t;
        coldest = hct;
      }
      if (t >= warmest_temperature) {
        warmest_temperature = t;
        warmest = hct;
      }
    }
  }

  double relative(const Hct& hct) const {
    const double range = warmest_temperature - coldest_temperature;
    return range == 0.0 ? 0.5 : (raw_temperature(hct) - coldest_temperature) / range;
  }
};

}  // namespace

std::vector<Hct> analogous(const Hct& input, int count, int divisions) {
  const Temperatures temperatures(input);
  const auto& by_hue = temperatures.by_hue;
  const auto start_hue = static_cast<int>(std::round(input.hue()));
  const auto at = [&](int hue) -> const Hct& { return by_hue[static_cast<std::size_t>(sanitize_degrees(hue))]; };
  const Hct& start = by_hue[static_cast<std::size_t>(start_hue)];
  double last = temperatures.relative(start);
  std::vector<Hct> all{start};
  double absolute_total = 0;
  for (int i = 0; i < 360; ++i) {
    const double t = temperatures.relative(at(start_hue + i));
    absolute_total += std::abs(t - last);
    last = t;
  }
  int hue_addend = 1;
  const double step = absolute_total / divisions;
  double total = 0;
  last = temperatures.relative(start);
  while (static_cast<int>(all.size()) < divisions) {
    const Hct& hct = at(start_hue + hue_addend);
    const double t = temperatures.relative(hct);
    total += std::abs(t - last);
    double desired = static_cast<double>(all.size()) * step;
    bool satisfied = total >= desired;
    int index_addend = 1;
    while (satisfied && static_cast<int>(all.size()) < divisions) {
      all.push_back(hct);
      desired = static_cast<double>(all.size() + static_cast<std::size_t>(index_addend)) * step;
      satisfied = total >= desired;
      ++index_addend;
    }
    last = t;
    ++hue_addend;
    if (hue_addend > 360) {
      while (static_cast<int>(all.size()) < divisions) all.push_back(hct);
      break;
    }
  }
  std::vector<Hct> answers{input};
  const auto size = static_cast<long>(all.size());
  const auto ccw = static_cast<long>(std::floor((static_cast<double>(count) - 1.0) / 2.0));
  for (long i = 1; i <= ccw; ++i) {
    long index = -i;
    while (index < 0) index += size;
    if (index >= size) index %= size;
    answers.insert(answers.begin(), all[static_cast<std::size_t>(index)]);
  }
  const long cw = count - ccw - 1;
  for (long i = 1; i <= cw; ++i) {
    long index = i;
    if (index >= size) index %= size;
    answers.push_back(all[static_cast<std::size_t>(index)]);
  }
  return answers;
}

Hct complement(const Hct& input) {
  const Temperatures temperatures(input);
  const auto between = [](double angle, double a, double b) { return a < b ? a <= angle && angle <= b : a <= angle || angle <= b; };
  const double coldest_hue = temperatures.coldest.hue();
  const double warmest_hue = temperatures.warmest.hue();
  const double range = temperatures.warmest_temperature - temperatures.coldest_temperature;
  const bool cold_to_warm = between(input.hue(), coldest_hue, warmest_hue);
  const double start = cold_to_warm ? warmest_hue : coldest_hue;
  const double end = cold_to_warm ? coldest_hue : warmest_hue;
  const double wanted = 1.0 - temperatures.relative(input);
  double smallest = 1000.0;
  Hct answer = temperatures.by_hue[static_cast<std::size_t>(std::round(input.hue()))];
  for (int addend = 0; addend <= 360; ++addend) {
    const double hue = sanitize_degrees(std::fma(1.0, static_cast<double>(addend), start));
    if (!between(hue, start, end)) continue;
    const Hct& candidate = temperatures.by_hue[static_cast<std::size_t>(std::round(hue))];
    const double relative = (raw_temperature(candidate) - temperatures.coldest_temperature) / range;
    if (const double error = std::abs(wanted - relative); error < smallest) {
      smallest = error;
      answer = candidate;
    }
  }
  return answer;
}

}  // namespace blx::material
