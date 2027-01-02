// ── Automation harness: SatelliteSim's commands ─────────────────────────────────────────────────
// The command language itself (parsing, queue, run folder, live inbox) is src/Harness.h/.cpp; this
// file is what each command DOES to the sim. Reference with examples: docs/HARNESS.md. Keep that
// document's command table in step with harnessExec() below — it is what other agents read.
//
// Everything here runs at the top of buildUI (harnessTick), i.e. before this frame's camera
// derivation, recordCompute and draws: a command's effect is in the very frame it ran in, and a
// `capture` issued after it records that frame.
#include "../FrameProfile.h"
#include "UIPalette.h"
#include "SatelliteSim.h"
#include "SatPhotometry.h"
#include "Launches.h"
#include "Ambience.h"
#include "../AudioSystem.h"
#include "../WebSound.h"
#include "../Harness.h"
#include "../Log.h"
#include "../MusicAnalysis.h"
#include "version.h"
#include "clay.h" // ui click: element lookup

#include <nlohmann/json.hpp>

#include <algorithm>
#include <map>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <filesystem>
#include <sstream>
#include <stdexcept>
#include <string_view>

#ifdef __EMSCRIPTEN__
extern "C" double vkw_gpu_ms();
extern "C" void vkw_report(double *o);
extern "C" void vkw_overlap(int on);
extern "C" void vkw_old(const char *names);
extern "C" void vkw_stand(int groups, int times, int end);
extern "C" void vkw_handing(double *o);
extern "C" void vkw_align(int on);
extern "C" void vkw_per(int n);
extern "C" void vkw_skip(const char *names);
extern "C" void vkw_time_passes(int on);
extern "C" double vkw_gpu_reference(), vkw_gpu_memory_reference();
extern "C" const char *vkw_pass_times();
#endif

namespace fs = std::filesystem;
using harness::Status;
using nlohmann::json;

void formatSimClock(double tJ2000, char *buf, size_t n, bool withDate); // SatelliteSim.cpp
namespace launchsim { double demElevCpu(double latDeg, double lonDeg); double shoreDistCpu(double latDeg, double lonDeg); }   // (the storm surge's state)

namespace
{
[[noreturn]] void fail(const std::string &msg) { throw std::runtime_error(msg); }

std::string lower(std::string s)
{
    for (char &c : s)
        c = (char)tolower((unsigned char)c);
    return s;
}

bool ieq(const std::string &a, const char *b) { return lower(a) == lower(std::string(b)); }

double parseNum(const std::string &s, const char *what)
{
    char *end = nullptr;
    double v = strtod(s.c_str(), &end);
    if (s.empty() || end == s.c_str() || *end != '\0')
        fail(std::string(what) + ": expected a number, got '" + s + "'");
    return v;
}

// Civil date <-> days since 1970-01-01 (proleptic Gregorian; H. Hinnant's algorithms).
int64_t daysFromCivil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = (unsigned)(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}
void civilFromDays(int64_t z, int64_t &y, unsigned &m, unsigned &d)
{
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = (int64_t)yoe + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
}

// The sim's clock is seconds since J2000 = 2000-01-01T12:00:00 UTC, and its Earth rotation angle is GMST
// (satphot::earthRotationAngle), so a `time set` UTC is the real one.
constexpr int64_t kJ2000Unix = 946728000;

double j2000FromIso(const std::string &iso)
{
    int Y = 0, M = 0, D = 0, h = 0, mi = 0;
    double sec = 0.0;
    int n = sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%lf", &Y, &M, &D, &h, &mi, &sec);
    if (n < 3)
        n = sscanf(iso.c_str(), "%d-%d-%d %d:%d:%lf", &Y, &M, &D, &h, &mi, &sec);
    if (n < 3 || M < 1 || M > 12 || D < 1 || D > 31)
        fail("time: expected an ISO time like 2036-06-21T02:10:00Z, got '" + iso + "'");
    const int64_t days = daysFromCivil(Y, (unsigned)M, (unsigned)D);
    return (double)(days * 86400 - kJ2000Unix) + h * 3600.0 + mi * 60.0 + sec;
}

std::string isoFromJ2000(double t)
{
    const double unixS = t + (double)kJ2000Unix;
    int64_t days = (int64_t)std::floor(unixS / 86400.0);
    double sod = unixS - (double)days * 86400.0;
    int64_t y;
    unsigned m, d;
    civilFromDays(days, y, m, d);
    int hh = (int)(sod / 3600.0);
    int mm = (int)((sod - hh * 3600.0) / 60.0);
    double ss = sod - hh * 3600.0 - mm * 60.0;
    char buf[48];
    snprintf(buf, sizeof(buf), "%04lld-%02u-%02uT%02d:%02d:%06.3fZ", (long long)y, m, d, hh, mm, ss);
    return buf;
}

float azDegOf(const glm::vec3 &enu) { return glm::degrees(atan2f(enu.x, enu.y)); }
float elDegOf(const glm::vec3 &enu) { return glm::degrees(asinf(glm::clamp(enu.z, -1.0f, 1.0f))); }

// Output names become file names.
std::string safeName(const std::string &s)
{
    if (s.empty())
        fail("a name is required");
    std::string o;
    for (char c : s)
        o += (isalnum((unsigned char)c) || c == '-' || c == '_' || c == '.') ? c : '_';
    return o;
}

bool pngSize(const std::string &path, uint32_t &w, uint32_t &h)
{
    std::ifstream f(path, std::ios::binary);
    unsigned char b[24];
    if (!f.read((char *)b, 24))
        return false;
    w = (b[16] << 24) | (b[17] << 16) | (b[18] << 8) | b[19];
    h = (b[20] << 24) | (b[21] << 16) | (b[22] << 8) | b[23];
    return true;
}

// `set a.b.c v`: value as JSON when it parses (numbers, true/false, arrays, quoted strings), else a
// bare string.
json parseValue(const std::string &v)
{
    try
    {
        return json::parse(v);
    }
    catch (...)
    {
        return json(v);
    }
}

const json *lookupPath(const json &root, const std::string &dotted)
{
    const json *cur = &root;
    size_t start = 0;
    while (start <= dotted.size())
    {
        size_t dot = dotted.find('.', start);
        std::string part = dotted.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (cur->is_array() && !part.empty() && part.find_first_not_of("0123456789") == std::string::npos)
        {
            const size_t i = (size_t)std::stoul(part); // an index into an array (cine.shots.0.keys.1.t)
            if (i >= cur->size())
                return nullptr;
            cur = &(*cur)[i];
        }
        else if (!cur->is_object() || !cur->contains(part))
            return nullptr;
        else
            cur = &(*cur)[part];
        if (dot == std::string::npos)
            break;
        start = dot + 1;
    }
    return cur;
}

json patchFor(const std::string &dotted, const json &value)
{
    json root = json::object();
    json *cur = &root;
    size_t start = 0;
    while (true)
    {
        size_t dot = dotted.find('.', start);
        if (dot == std::string::npos)
        {
            (*cur)[dotted.substr(start)] = value;
            break;
        }
        cur = &(*cur)[dotted.substr(start, dot - start)];
        start = dot + 1;
    }
    return root;
}

const char *kHelp =
    "wait <frames> [maxs=2] | wait seconds <s> | wait settle [frames] [maxs=2] [ground=15] | wait settle auto [max=160] [min=40] [thr=0.1] [hold=4] [noise=1.5] [maxs=2] | wait terrain [maxs=30]; "
    "time [set <iso>|add <s>|sun <el deg|noon|midnight> [rising|setting]|pause|play|scale <label>|reverse on/off]; "
    "observer lat= lon= [agl=|alt=] | observer place=<name>; beams [list|vol] | beams go [rank=] [dist_km=] [bearing=] [agl=|alt=] [look=site|up|none]; snapshot <profile_log.jsonl> [index=-1] [settings=on|off] [clamp=on] [drift=intro|default]; report list [dir] | report info <issue dir> | report load <issue dir> [shot=1] [settings=on|off] [clamp=on] [trail=on|off] | report shot [note] [new=1] [title=] [bar=1] | report mark [issue] shot= [pin=x,y|off] [rect=x,y,w,h|off] | report export [issue]; drift [default] [phase=] [rate=]; intro [state|play [at=<s>] [bench=1] [first=1]|skip|notice off]; camera [az= el= fov= roll=] | camera look|track <sun|moon|sel|planet name|off>; "
    "select sat <i> | select const <name> [n=<k>] | select planet <name> | select star <name> | select moon | select none; trace [refine=0|1] [at=<t>] [sweep=<s>] [step=0.02] [above=-5] [export=1]; follow [off] [offset=x,y,z]; track [on|off]; viewer [aim=free|observer|toward|sun] [light=live|studio] [glare=on|off] [shadows=on|off] [dist=<radii>]; "
    "lobex [open|close] [sat=<i>|selected] [colour=lobe|mag|shadow] [sun=|earth=|occ=|auto=on|off] [range=<b>,<f>] [lobe=<n>|none] [pointer=<lon>,<lat>|off] [grid|sunmark|you|earthmark|glints|trail=on|off] [tint=on|off] [look=you|sun|<lon>,<lat>]; "
    "storms map [level=0-5] | lone [km=2000]; satstats [state|open|close|sweep <night|24h|solstice|live>|pin [clear]|export <csv|json>] [mag=<v>] [elev=0|10|20|30] [mode=phys|sky] [group=const|cat] [inst=rubin|wide|deep|allsky] [tab=counts|time|dist] [metric=counts|trails|nsb] [xaxis=time|sun]; "
    "const <name|all> on|off [highlight=on|off] | const list; roster list | sets | set <id>|main | remove <name> | add <name>; orbits [state] | <name>|all on|off | terminator|equator on|off | alt <km> | width <px> | opacity <a> | next <name> align|extreme; set <section.key> <value>; get [section[.key]]; expect <key|cine.path> <value> [tol=]; "
    "exposure [auto|hold|fast]; "
    "preset <name> (on a phone also Full); vram [replace=0|1] [margin_mb=] [rebuild=1] [list=<n>] [hog=<MB>]; knockout <none|mask|+key|-key ...> | knockout list; capture <name> [ui=on] [crop=x,y,w,h] [scale=s] [wait=1]; photo <name> [scale=1-4] [frames=N]; "
    "state [name]; probe <x> <y>; perf [frames=N] [name=]; gpu time|passes [frames=N] [turn=<deg/s>] [quiet=1]|old <stream.news.clock>|none|stand [groups=] [times=] [then=busy|lost]|skip <shader,...|none>|overlap on|off|align on|off|pieces <n>|shadows <s>|cool auto|0|1|flight on|off|lamps on|off|check|models <m> [shadowed=] [window=0|1] [keep=0|1] [glints=window|whole|off|check]|slots on|off|stay|move|list [w=] [h=]|short [on|off] [bound=0|1] [rest=0|1] [view=0|1|2] [merge=0|1] [high=0|1] [lit=0|1] [water=0|1] [hold=<ms>] [moving=0|1] [check=<n>] [piece=] [guess=0|1] [lists=0|1] [fast=0|1]; hitches [clear|threshold <ms>] [top=] [list=]; sweep; shaders reload [march=<spv>] [walk=<spv>] [light=<spv>] [shade=<spv>] [composite=<spv>] [cdc=<spv>] [far=<spv>] [brick=<spv>] [nlc=<spv>] [smoke_layer=<spv>] [bolt=<spv>] [sky=<spv>] [sky_taa=<spv>] [sky_lite=<spv>] [wg=<X>x<Y>]; lightning [spawn kind= dist_km= az= ...|check [off]|rebuild|ground [level=] [line=] [point=] [rain=]|light [side=] [single=] [src_m=] [level=] [ncap=] [e_side=] [e_single=] [e_skin_m=] [e_level=] [e_od=] [e_od_light=] [e_view=]|color [gain=] [core=r,g,b] [sheath=r,g,b] [sheath_share=] [sheath_order=] [sheath_leader=] [sheath_m=] [sheath_taper=] [glow=r,g,b] [glow_share=] [wet=r,g,b] [wet_share=] [wet_wide=] [wet_floor=] [wet_gain=] [air=r,g,b] [cloud=r,g,b] [reset=1] [knock=<bits>]|stats on|off|reset|[name]|goto id=|t= [at=] [sync=1]|map [minutes=5] [range=] [rows=] [open=1] [strikes=0|1] [clear=1]] | lightning thunder log on|off|clear | state [name] | save <name> | load <file> | sim [name] [dt_ms=] [seconds=] [speed=] [hold_at=] [hold_s=] [jitter=]; eclipse solar|lunar; skyevents [state]|events|list <kind>|watch <solar|lunar|conjunction|occultation|moonglint|meteors|comet|supernova|cme|cometstorm|row|special <0-3>|aurora [t=]> [n=]|spaceweather; stars [state]|find <name>|select <name>|skymag [az= el=]; sensor [state]|list|use <id> [mode=window|binned] [bin=] [dx= dy=] [filter=<B|V|R|I|L|g|r|ha|oiii|sii|none>]|point [az= alt=|ra= dec=|sat=<i>|best lead=<s>] [roll=]|set [track=fixed|altaz|equatorial|sat] [sat=] [t=] [substep=] [seeing=] [extinction=] [sky=<mag>|model] [stars= planets= sats= bg= nebulae=] [underlay=] [satlimit=] [accum=auto|compute] [filter=] [scene= scenemw=counts|panorama|0|1 scenezod= occlude=0|1] [scenesplit=auto|0|1] [sceneframes=] [sceneage=<s>] [city=0|1] [mirror=0|1]|star ra= dec= mag=|maglim=<offset> [bv=]|star here mag=|maglim=|star clear|expose [t=] [live=1] [wait=1]|stats [x= y=|ra= dec=] [r=]|sats [n=]|dump [file=]|png [file=] [black= white= beta=]|stretch [auto] [black= white= beta=] [linked=0|1] [neutral=0|1]|view on|off|clear|off|psf [model=pupil|gaussian] [defocus=<waves>] [focus_um=] [mask=none|bahtinov|instrument] [maskrot=] [period=] [vanes=<n>|instrument] [vanewidth=] [vanerot=] [blades=<n>|instrument] [bladerot=] [floor=<sigma>] [budget=] [far=0|1] [wing=0|1] [smooth=0|1] [grid=] [reset=1] [ee=<r_px,..> [phase=<fx>,<fy>] [band=<i>]]; sensorscene [state]|render [id=<instrument>|fw= fh=] [az= alt= roll=] [g=<pre-gain>|auto] [gains=physical|eye] [bg= mw= zod=0|1] [airglow=0|1] [frames=]|probe [x= y=|az= alt=] [r=] [id=]|dump [file=]|png [file=] [black= white= beta=]|off; sensor cam [state]|on|off|set [seed= bias= hot= hotrate= shot= read= combine=mean|sigclip|live kappa= align=sky|sensor save= budget= starlimit=]|seq n= [t=] [gap=] [live=1] [wait=0] [save=]|stop|wait|recombine [combine=] [kappa=]|view electrons|raw|stack|rejected|live|live_rejected|export|stats [what=] [x= y= w= h=]|png [what=] [file=] [black= white= beta= linked=0|1]|bench [w= h=]|display [mode=camera|auto|manual|default] [black= mid= white=]|hist [bins=1]|save [fmt=png|jpg] [path=]; sensor sky [deep= fill= dso=0|1] [frac=<f>] [cap=<n>] [once=0|1] [path=0|1] [pathtol=<px>] [pathsig=<f>]|sky stars [file=]|sky objects|sky reload [dir=]; sensor nebula [on|off|list] [underlay=0|1] [nodes=0|1] [feather=<f>] [cache=<MB>] [flush=1]; moonbase [state]|windows [days=] [limit=] [jitter=]|base <i> [lean=] [jitter=]; meteors [state]|count [minutes=] [lm=] [shower=]|force [kind=meteor|fireball|bolide] [shower=] [mag=] [az=] [el=] [v=] [delay=]|go [shower=]; comets [state]|list [days=]|watch [k|great] [days=] [sun_max=] [orbit=1]; aurora [next <kp>|substorm|kp <v>|auto]; missions [state]|go <i|twilight|crew|fury|fury_night> [watch=1]|reflectors [row=<i>]|mitigation [focus=starmind|reflect] (matte booms: set photometry.reflect_matte_booms on|off)|watch <k>|watch ev=<i>|tab <name>; weather [state]|radar [range=50|150|400] [clouds=] [labels=] [loop=]|go <k> [list=near|world]|watch <k>|cyclones [basin=]|cyclone <name> [go=near|orbit|eye|landfall] [watch=1] [milestone=]|tab <name>; launch [state]|wait [maxs=30]|list [hours=]|next [when=any|twilight|day|night]|look [stage=]|select [kind=] [member=] [easing=1]|reentry|vent|ship|check|padstats [hours=]|range [hours=] [tracks=] [vehicle=] [file=]; deploy [state]|stats [from=] [to=] [step=]; bookmark add [name] [id=] [scale=] [paused=]|go <n>|update <n>|rename <n> <name>|delete <n>|restore|list; pad <a|b|x|y|start|view|up|down|left|right|...> [x= y=]; fps on|off|state; mouse move dx= dy= [frames=] | mouse click left|right [x= y=] | mouse scroll dy= | mouse aim <Id>[:i] [tol=] [frames=]; hints on|off|reset|state|set <gate> [0|1]|force <n>|gap [s=] [pad=0|1]; events list|state|on|off|fire <id> [total=0|1]|ack [choice=1|2|3] [soft=1]; debugview <off|normals|detail|steps|albedo|shadow|rough|elevzebra|distzebra|oceanrefl..|cloudairsplit..|mwskymag>; ui show|hide|scale <x> [auto=0|1] [dpi=<x>]|open <win> [tab=]|close <win|all>|click <Id>[:i]|hover <Id>[:i]|off|type <text>|key <name>|scroll <Id>[:i] <px|+px>|dump [name]|phone <menu|places|time|view|constellations|selection|peek|half|full|close|show|hide|fly|nofly|back>; cine new|name|shot|key|play|export|preview <file> [shot=] [scale=] [fps=]|save|load|state|stop; "
    "sensor set fnum=<N>|wide (a camera lens's stop); sensor set sunflare=0|1 (the Sun's flare for the instrument); sensor set solar=nd5|nd3.8|none (a solar filter on any instrument); sensor set track=sun [sunoff=<right>,<up> arcsec] (the disc centred, its axis up); sensor video [state]|start [mode=trails|lapse|realtime source=sensor|eye t= gap= subs= tail= stack=lighten|add speed= frames= seconds= fps= size=WxH iso= skye=r,g,b white= levels=night|asshot|auto|manual sky= gain= neutral= grain= scene= settle= mono= samples= eyegain= kbps= seed= out= keeptime= keep= wait=0]|set ...|wait|stop; sensor live [on|off] [grid=1]; sensor meter [mode=average|centre|highlight] [comp=<EV>] [auto=0|1] [frames=] [every=<s>] [read=0] [apply=1] [shoot=1 [n=] [gap=] [live=1] [wait=0] [check=1] [png=<name>]]; "
    "touch tap|press x= y= | drag|flick|pan2 x0= y0= x1= y1= | pinch x= y= d0= d1= | twist x= y= d= deg= [s=] | gyro on|off | tilt alpha= beta= gamma= [screen=] [north=0] | tilt off | move [x=] [y=] [climb=] [boost=] | check | state (phone mode; CSS pixels); "
    "window <W>x<H>; path clear|key <t> ...|goto <t>|play [fps=] [record=] [frames=] [video=]; video start [name] [fps=] [scale=] [ui=on] [forced=on] [sound=all|ambience|off]|stop|state; overlay text|label|clear ...; "
    "audio [state [name]] | audio record <name> [seconds=] [bus=] [solo=<layer>[+<layer>]] | audio expect <layers> [absent=] | "
    "audio force <layer> <gain|off> | audio music [next|prev|pause|play|end] | audio tonality [wait]; "
    "kessler [state] | wait days=<d> [done] [maxs=] (fails at once when live computation cannot finish in budget; prebake_hit, world_hash, eta_s) | breakup | collide | poscheck [n=] [ev=] [pair=1 vmax=] [kind=explosion] (axes: vrel, pieces, dust) | crossings [hours=24] [n=] [mates=] | savecache [out=] ...; "
    "sensor target find <text>|goto <text> [force=1]|state (photo mode's target lookup: deep-sky objects, nebula fields, named stars, planets, Moon, Sun, comets); "
    "limit [cmd=<s>] (the stall guard: a command still pending past its budget fails; maxs=<s> on any command = its budget, 0 = none; "
    "default 120 s, own defaults: photo/video stop 600, path play/bulkexport/sweep 1800, cine play/export 3600, perf 30+0.5/frame); log <text>; quit";
} // namespace

// ─── Lifecycle ────────────────────────────────────────────────────────────────────────────────────
// The aurora's activity this frame (SpaceWeather.h) for `state` and the `aurora` command.
nlohmann::json SatelliteSim::auroraStateJson() const
{
    const SpaceWeather &w = spaceWeather_;
    const AuroraOvalBounds b = auroraOvalBounds(w.kp);
    nlohmann::json j = {{"auto", auroraActivityAuto >= 0.5f}, {"kp", w.kp}, {"g_scale", geomagStormScale(w.kp)},
                        {"quiet", w.kpQuiet}, {"hss", w.hss}, {"cme", w.cme}, {"cme_peak_kp", w.cmePeakKp},
                        {"cme_hours", w.cmeHoursSince}, {"solar_cycle", w.cycle}, {"storm01", stormStrength}};
    j["oval_mlat_deg"] = {{"eq_midnight", 90.0 - b.eqMid}, {"eq_noon", 90.0 - b.eqNoon},
                          {"pol_midnight", 90.0 - b.polMid}, {"pol_noon", 90.0 - b.polNoon}};
    j["substorm"] = {{"intensity", w.subI}, {"minutes", w.subMinutes}, {"mlt_h", 24.0 + w.subMltRad * 12.0 / 3.14159265},
                     {"halfwidth_h", w.subHalfWRad * 12.0 / 3.14159265}, {"poleward_deg", w.subPoleDeg}};
    // The observer under the oval: magnetic latitude and MLT, and the oval's brightness overhead.
    {
        const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir)), ax = geomagPoleEcef();
        const glm::dvec3 m(auroraGpu_.midnight), e = glm::cross(ax, m);
        const double mlat = glm::degrees(std::asin(std::clamp(glm::dot(up, ax), -1.0, 1.0)));
        double mlt = std::atan2(glm::dot(up, e), glm::dot(up, m)) * 12.0 / 3.14159265;
        if (mlt < 0.0) mlt += 24.0;
        j["observer"] = {{"mlat_deg", mlat}, {"mlt_h", mlt}, {"oval_overhead", auroraOvalWeightCpu(auroraGpu_, up)}};
        // The aurora's light from above (cloud.auroraLight, auroraSkyLightCpu): the lines' integrals and the RGB.
        j["light"] = {{"green_int", auroraLightLines.x}, {"red_int", auroraLightLines.y},
                      {"rgb", {auroraLight.x, auroraLight.y, auroraLight.z}},
                      {"lum", glm::dot(auroraLight, glm::vec3(0.2126f, 0.7152f, 0.0722f))}};
    }
    return j;
}

void SatelliteSim::harnessInit()
{
    if (!harness::active())
        return;
    // A harness run starts in the scene, not the cinematic, and without first-run notices that would
    // otherwise sit in every UI capture for their first eight seconds.
    showIntro = false;
    fpsMode = false;       // menu mode, as every script before the FPS mode assumes (`fps on` turns it on; logic only)
    hintsHarnessOn_ = false; // nor the first run's hints (`hints on`; then `intro play` runs a pass as a first run)
    graphicsAutoNoticeTimer = 0.0f;
    crashRecoveryNoticeTimer = 0.0f;
    harnessRunner_ = new harness::Runner();
    std::string err;
    if (!harnessRunner_->begin(err))
    {
        fprintf(stderr, "[harness] %s\n", err.c_str());
        Log::line("harness: " + err);
        harnessRunner_->writeSummary("script_error", err);
        harnessQuit_ = true;
        return;
    }
    harnessRunner_->setBudgetFns([this](const harness::Command &c, double def) { return harnessCmdBudgetS(c, def); },
                                 [this](harness::Active &a) { harnessAbortCmd(a); });
    harness::startWatchdog(harnessRunner_);
}

// ── The stall guard (2026-11-18, h01) ────────────────────────────────────────────────────────────
// Every command has a wall budget; one still Pending past it fails (Runner::tick) instead of eating the run's --timeout
// (event_windows.satcmd sat 989 s in one `kessler wait days=1100` with a stale prebake). `maxs=<s>` on a command is its
// budget (0 = none). Without it: the long ones below have their own default; everything else the script's `limit cmd=`
// (default harness::kDefaultCmdBudgetS = 120 s). `wait` / `settle` already end themselves at their `maxs=` (Done,
// `capped`): their budget is that plus a grace, a backstop only.
double SatelliteSim::harnessCmdBudgetS(const harness::Command &c, double scriptDefault) const
{
    const std::string &n = c.name;
    const std::string sub = c.pos.empty() ? std::string() : lower(c.pos[0]);
    if (n == "limit")
        return 0.0;
    if (n == "wait" || n == "settle")
    {
        const bool seconds = n == "wait" && (sub == "seconds" || sub == "s");
        if (!seconds && c.has("maxs"))
        {
            const double m = c.num("maxs", 2.0);
            const bool settles = n == "settle" || sub == "settle"; // (which waits for the streamed ground first)
            return m > 0.0 ? m + 5.0 + (settles ? std::max(0.0, c.num("ground", 15.0)) : 0.0) : 0.0;
        }
        return c.has("maxs") ? std::max(0.0, c.num("maxs", 0.0)) : scriptDefault;
    }
    if (c.has("maxs"))
        return std::max(0.0, c.num("maxs", 0.0));
    // Own defaults: the commands whose normal run is long.
    if (n == "photo")
        return 600.0; // the HQ photo: scale 4 and 240 settle frames on a slow view
    if (n == "video" && sub == "stop")
        return 600.0; // the encoder finishing
    if (n == "sensor" && sub == "video")
        return 3600.0; // photo mode's video export: every frame its own exposure
    if (n == "path" && sub == "play")
        return 1800.0; // a recorded / video path: every frame encoded
    if (n == "cine" && (sub == "play" || sub == "export"))
        return 3600.0; // an HQ export
    if (n == "bulkexport" || n == "sweep")
        return 1800.0;
    if (n == "gpu")
        return c.num("maxs", 20.0) + 20.0;
    if (n == "perf")
    {
        double frames = 60.0;
        try
        {
            frames = c.num("frames", c.pos.empty() ? 60.0 : std::atof(c.pos[0].c_str()));
        }
        catch (const std::exception &)
        {
        }
        return std::max(scriptDefault, 30.0 + 0.5 * frames); // 2 fps worst case
    }
    return scriptDefault;
}

void SatelliteSim::harnessAbortCmd(harness::Active &a)
{
    const std::string &n = a.cmd.name;
    Log::line("harness: budget: " + a.error);
    if ((n == "wait" || n == "settle") && harnessSettleFrames_ > 0)
    {
        harnessSettleFrames_ = 0;
        harnessGroundHold_ = false;
        settleProbeWanted_ = false;
        timePaused = harnessSettleSavedPaused_;
    }
    if (n == "path" && a.scratch.is_object() && a.scratch.contains("pausedBefore"))
    {
        harnessFixedDtOverride_ = 0.0f;
        timePaused = a.scratch["pausedBefore"].get<bool>();
        if (video_.recording())
            video_.stop();
    }
    if (n == "cine" && cineActive())
        cineStop("harness budget");
    // (A photo video goes on: `sensor video wait` takes it up again, `sensor video stop` ends it.)
    if ((n == "sensorscene" || n == "sensor") && photoSceneBusy() && !photoVideoBusy())
        photoSceneFinish(); // (gives the camera and the eye's gains back)
}

float SatelliteSim::frameDt(float realDt)
{
    if (cineFixedDt_ > 0.0f)
        return cineFixedDt_;   // a cinematic export owns the clock (review 17)
    if (harnessRunner_ && harnessFixedDtOverride_ > 0.0f)
        return harnessFixedDtOverride_;
    if (harnessRunner_ && harnessSettleFrames_ > 0)
        return harnessGroundHold_ ? 0.0f : kHarnessSettleDt;
    if (const float d = photoVideoDt(); d > 0.0f)
        return d; // photo mode's video of the eye's view: each frame a sample of the shutter
    if (videoForcedActive())
        return videoForcedStep(realDt); // an every-frame recording: 1 / fps whatever the frame took (SatelliteSimVideo.cpp)
    if (!harnessRunner_)
        return realDt;
    const float f = harness::options().fixedDt;
    return f > 0.0f ? f : realDt;
}

void SatelliteSim::harnessTick()
{
    FPROF_SCOPE("harnessTick");
    if (!harnessRunner_ || harnessQuit_)
        return;
    if (harnessTrack_ != 0)
    {
        glm::vec3 d;
        if (harnessLookDir(harnessTrack_, harnessTrackPlanet_, d))
            aimCameraAzEl(azDegOf(d), elDegOf(d));
    }
    harnessRunner_->tick([this](harness::Active &a) { return harnessExec(a); });
    const bool done = harnessRunner_->quitRequested() ||
                      (harness::options().exitWhenDone && harnessRunner_->scriptFinished());
    if (done)
    {
        harnessRunner_->writeSummary(harnessRunner_->errorCount() ? "errors" : "ok");
        harnessQuit_ = true;
    }
}

// Aiming the camera from the harness goes through SatelliteSim::aimCameraAzEl() (it is shared with the
// selection panel's Track lock, so it lives next to updateTrack() in SatelliteSim.cpp): obsFacing is
// the authority, and buildUI derives camera.azDeg from it every frame, so both are set there.

bool SatelliteSim::harnessLookDir(int track, int planet, glm::vec3 &d)
{
    switch (track)
    {
    case 1:
        if (selectedStarIndex >= 0 && selectedSatIndex < 0 && selectedPlanetIndex < 0)
            return starEnuNow(selectedStarIndex, d);
        if (selectedMoon && selectedSatIndex < 0 && selectedPlanetIndex < 0)
            return moonDrawnEnu(d);
        if (selectedPlanetIndex >= 0)
            return harnessLookDir(4, selectedPlanetIndex, d);
        if (selectedSatIndex < 0)
            return false;
        updateSelectedSkyDir();
        d = selSkyDirCpu;
        return true;
    case 2:
        d = glm::vec3(sunDirENU);
        return true;
    case 3:
        d = glm::vec3(moonDirENU);
        return true;
    case 4:
    {
        if (planet >= kPlanetCount && planet < kPlanetBodyCount && planetMapped)
        {   // a Galilean moon: its drawn direction (last frame's)
            d = glm::normalize(static_cast<const GpuSatVisible *>(planetMapped)[planet].skyDir);
            return true;
        }
        if (planet >= kPlanetBodyCount) // a star (SatelliteSimStars.cpp): kPlanetBodyCount + its index
            return starEnuNow(planet - kPlanetBodyCount, d);
        if (planet < 0 || planet >= kPlanetCount)
            return false;
        const glm::dvec3 e = planetStates[planet].eciDir;
        d = glm::normalize(glm::vec3((float)glm::dot(e, glm::dvec3(eci2enuX)), (float)glm::dot(e, glm::dvec3(eci2enuY)),
                                     (float)glm::dot(e, glm::dvec3(eci2enuZ))));
        {   // where it is drawn: the air lifts it (a 0.5-deg field near the horizon is narrower than the refraction)
            glm::vec3 r = d;
            float ao, sc;
            if (refrTable.valid && refractEnu(r, ao, sc))
                d = glm::normalize(r);
        }
        return true;
    }
    }
    return false;
}

// ─── Camera paths ─────────────────────────────────────────────────────────────────────────────────
SatelliteSim::HarnessCamKey SatelliteSim::harnessEvalPath(double t) const
{
    return cineEval(const_cast<SatelliteSim *>(this)->cineKeys(), t);
}
void SatelliteSim::harnessApplyCam(const HarnessCamKey &k)
{
    if (followActive)
        stopFollow();
    stopTrack(); // a scripted camera key is an explicit aim, so it releases the selection's Track lock
    const double la = glm::radians(glm::clamp(k.lat, -89.999, 89.999)), lo = glm::radians(k.lon);
    camSetEyeDir(glm::dvec3(std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la)));
    obsHeightOffset = (float)std::max(0.0, k.alt);
    camAimAzEl(k.az, k.el, 90.0, false);
    camera.fovYDeg = glm::clamp((float)k.fov, SkyCamera::kMinFovDeg, SkyCamera::kMaxFovDeg);
    if (k.hasSim)
    {
        const double days = std::floor(k.simT / 86400.0);
        simDayJ2000 = (int64_t)days;
        simSecInDay = k.simT - days * 86400.0;
    }
}

// ─── State snapshot ───────────────────────────────────────────────────────────────────────────────
// Everything needed to reproduce (and interpret) a frame. It is written beside every capture.
SAT_SELDOM json SatelliteSim::harnessStateJson()
{
    const double tS0 = harness::nowS();
    json j;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    j["time"] = {{"utc", isoFromJ2000(t)},
                 {"j2000_s", t},
                 {"paused", timePaused},
                 {"scale", kTimeLabels[std::clamp(timeScaleIdx, 0, kNumTimeScales - 1)]},
                 {"reverse", timeDir < 0.0f}};
    // Video memory (2026-12-12): the OS's usage / budget for this process over the device-local heaps, and VMA's own
    // allocations. Past the budget, Windows places new device-local allocations in system memory and leaves them there.
    if (ctx_)
    {
        const VulkanContext::DeviceLocalBudget b = ctx_->deviceLocalBudget();
        const double MB = 1.0 / (1024.0 * 1024.0);
        j["vram"] = {{"usage_mb", b.usage * MB}, {"budget_mb", b.budget * MB}, {"vma_alloc_mb", b.vmaBytes * MB},
                     {"vma_block_mb", b.vmaBlockBytes * MB}, {"scaled_targets_rebuilt", vramScaledRebuilds_}};
    }
    // obsHeightOffset is an altitude above sea level floored at the ground (see `observer`), so the
    // eye is at max(ground, offset) (+2 m). The ground is the GPU's (DEM + detail, last completed
    // frame) unless the depth pass is knocked out; then the CPU's coarse DEM copy.
    const bool gpuGround = harnessGpuGroundValid();
    const float ground = gpuGround ? terrainFrameMapped[1] : obsTerrainH;
    const float eyeAsl = std::max(ground, obsHeightOffset);
    j["observer"] = {{"lat_deg", obsLatDeg},
                     {"lon_deg", obsLonDeg},
                     {"alt_m", eyeAsl},
                     {"agl_m", eyeAsl - ground},
                     {"ground_m", ground},
                     {"terrain_clip", {{"active", terrainClipActive()}, {"supported", tcSupported}, {"finest_level", tcFinest},
                                       {"baked_texels", tcBakedTexels}, {"stream", terrainStreamState()}, {"flight", {{"mode", (int)groundFlight_}, {"frames", groundFlightDone_[0]}, {"pieces", groundFlightDone_[1]}, {"tiles", groundFlightDone_[2]}, {"record_copies_most", groundFlightDone_[3]}}}}},
                     {"terrain_raster", {{"active", trActiveNow}, {"supported", trSupported}, {"env_off", trEnvOff},
                                         {"cells_of_256", trSectorsDrawn}, {"w", trW}, {"h", trH}}},
                     {"ground_source", gpuGround ? "gpu" : "cpu"},
                     {"terrain_cpu_m", obsTerrainH},
                     {"height_offset_m", obsHeightOffset},
                     {"following", followActive}, {"follow_flight", followFlight},
                     {"follow_last", std::string(followLastLabel)}};
    // The camera rig's double state (2026-11-14): the eye's direction (ECEF unit) and the look direction; lat_deg /
    // lon_deg above are float caches (~0.2-1.6 m), too coarse to measure a slow walk.
    j["observer"]["eye_dir_ecef"] = {camEyeDir.x, camEyeDir.y, camEyeDir.z};
    // The bottom bar's nearest-place label (2026-12-02, SatelliteSimPlaces.cpp): "" = hidden.
    j["observer"]["nearest_place"] = {{"name", std::string(nearestPlaceName_)}, {"dist", std::string(nearestPlaceDist_)},
                                      {"tip", std::string(nearestPlaceTip_)}, {"scan_us", nearestPlaceScanUs_}};
    j["camera_rig"] = {{"fwd_ecef", {camFwd.x, camFwd.y, camFwd.z}}, {"up_ecef", {camUp.x, camUp.y, camUp.z}},
                       {"el_deg", camElDeg()}, {"roll_deg", camRollDeg()}, {"level_active", camLevelActive()},
                       {"level_enabled", camLevelEnabled}, {"level_km", camLevelAltKm}, {"eye_alt_m", camEyeAltM()},
                       {"adopted_writes", camAdoptLogs}};
    if (followActive)
    {
        j["observer"]["follow"] = {{"sat", followSatIndex},
                                   {"offset_m", {followOffset.x, followOffset.y, followOffset.z}},
                                   {"label", std::string(followLabel)},
                                   {"handover_m", glm::length(followHandD)},
                                   {"camera_asl_m", glm::length(followObsEcef) - satphot::kEarthRadiusM},
                                   {"dist_to_target_m", glm::length(followObsEcef - followLastP)},
                                   {"flight_rel", followFlightRel},
                                   {"aim_lock", followAimLock},
                                   // (2026-10-21) the camera along the object's motion over the ground (< 0: behind it)
                                   {"cam_along_motion_m", glm::dot(followObsEcef - followLastP, followFwdRefEcef)},
                                   {"default_side_dot", followDefaultSideDot}};
        if (followIsTransient())
            j["observer"]["follow"]["transient"] = {{"kind", (int)followTrCur.kind}, {"stage", (int)followTrCur.stage},
                                                    {"key", followTrKey}, {"waiting_for_kind", (int)followWantKind},
                                                    {"alt_km", (glm::length(followTrCur.pos) - satphot::kEarthRadiusM) / 1000.0},
                                                    {"tau_s", followTrCur.tau}};
    }
    j["camera"] = {{"az_deg", camera.azDeg}, {"el_deg", camera.elDeg}, {"fov_y_deg", camera.fovYDeg},
                   {"roll_deg", camera.rollDeg}, {"tracking", trackActive}};
    {
        const float ls = camera.lookSens();
        j["camera"]["cinematic"] = {{"latched", cinematicLatched}, {"alt_mode", cinematicMode},
                                    {"yaw_deg_s", cinematicYawVel * ls}, {"pitch_deg_s", cinematicPitchVel * ls},
                                    {"coast_deg_s", cineCoastDegS_}, {"held", camera.captured || harnessDragFrames_ > 0},
                                    {"skip_frames", lookSkipFrames_}};
    }
    j["camera"]["fps_mode"] = fpsMode; // the FPS camera mode's setting (`fps state` has the rest)
    j["camera"]["fps_live"] = fpsLive_;
    const glm::vec3 sun(sunDirENU), moon(moonDirENU);
    j["air"] = {{"mie_gain", airMieGain()}, {"aod_550_place", airAodPlace_}, {"aod_550_today", airAodToday_}, {"by_place", hazeByPlace}};
    j["sun"] = {{"az_deg", azDegOf(sun)}, {"el_deg", elDegOf(sun)}, {"size_x", sunSizeScale},
                {"drawn_radius_deg", glm::degrees(sunAngRTrue * std::clamp(sunSizeScale, 0.25f, 4.0f))}};
    // The global exposure (SatelliteSim.h): the user's EV, the metered auto offset and the meter's
    // last reading of the displayed frame (linear mean, fraction clipped white).
    j["potato_table"] = {{"bakes", potatoSkyBakes}, {"cause", potatoSkyCause}};
    j["sky_kept"] = {{"kept", skyKeptN_}, {"drawn", skyDrawnN_}, {"why", skyDrawnWhy_}};   // (a phone's still view: SatelliteSim.h, skyHold_)
    j["exposure"] = {{"ev", cv2ExposureEV}, {"auto_ev", autoExposureEV}, {"global_ev", globalExposureEV()},
                     {"sat_adapt_mag", satAdaptMag}, {"sat_adapt_lum", satAdaptLum}, {"sat_adapt_frame_lum", satAdaptFrameLum},{"sat_adapt_frame_mag", satAdaptFrameMag}, {"sat_gain_mag", satDisplayGainMag()},
                     {"meter_mean", meterMeanLum}, {"meter_clip", meterClipFrac},
                     {"hi_level", meterHiLevel_}, {"hi_want", meterHiWant_}};
    j["moon"] = {{"az_deg", azDegOf(moon)}, {"el_deg", elDegOf(moon)}, {"illum", moonIllumFrac}, {"brightness_vs_full", moonDirENU.w},
                 {"dist_km", moonDistM * 1e-3},
                 {"sep_from_sun_deg", glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(moon), glm::normalize(sun)), -1.0f, 1.0f)))},
                 {"drawn_radius_deg", glm::degrees(moonAngR)}, {"sun_radius_deg", glm::degrees(sunAngRTrue)},
                 {"sun_seen_frac", moonEclipseSolarObs}, {"sky_light_frac", moonEclipseSkyObs}, {"sky_exposure", skyExposure()}, {"solar_possible", moonEclipseSolarPossible},
                 {"lunar_possible", moonEclipseLunarPossible},
                 {"lunar_eclipse_light", {moonEclipseLight.x, moonEclipseLight.y, moonEclipseLight.z}},
                 {"lunar_eclipse_tint", {moonEclipseTint.x, moonEclipseTint.y, moonEclipseTint.z}},
                 {"brightness_vs_full_uneclipsed", moonLightUneclipsed}, {"eclipse_light_lum", moonEclipseLum}, {"eclipse_floor", moonEclipseFloor}, {"night_key_w", nightKeyLightENU().w},
                 {"libration_lon_deg", moonLibLonDeg}, {"libration_lat_deg", moonLibLatDeg}, {"pole_pa_deg", moonPolePADeg},
                 {"relief", moonRelief}, {"shadows", moonShadows}};
    {
        // The sub-lunar point (geocentric), for placing an observer relative to the Moon (e.g. beyond it).
        const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const glm::dvec3 mD = glm::normalize(glm::dvec3(moonDirECI));
        double lon = glm::degrees(std::atan2(mD.y, mD.x) - earthRotationAngle(tNow));
        j["moon"]["sublunar_lat_deg"] = glm::degrees(std::asin(mD.z));
        j["moon"]["sublunar_lon_deg"] = std::fmod(lon + 540.0, 360.0) - 180.0;
    }

    j["aurora"] = auroraStateJson();
    j["refraction"] = refractionJson();
    j["turbulence"] = turbWarpJson();
    {
        // The light-pollution dome, 16 sectors of 22.5 deg clockwise from north (sector i centred on
        // (i + 0.5) x 22.5): `gained` the linear dome satellites and stars dim by, `dark_sky` the eased
        // 0..1 pristine -> city value the Milky Way, zodiacal light and aurora gates read (darksky.glsl).
        json g = json::array(), e = json::array();
        for (int i = 0; i < kNumLightSectors; ++i) { g.push_back(lightDomeAz[i]); e.push_back(lightDomeEasedAz[i]); }
        j["light_dome"] = {{"gained", g}, {"dark_sky", e}};
        // The skyglow model (2026-10-28): the artificial sky brightness as mag/arcsec^2 (natural 22.0), at the zenith
        // and at 20 / 10 deg elevation (the darkest and brightest bearing), from the EASED values the renderer uses
        // (`target_*` = this place's, before easing), and the naked-eye limit at the zenith (starNelmZenith: + twilight
        // and the Moon).
        auto mag = [](float r) { return 22.0f - 2.5f * std::log10(1.0f + std::max(r, 0.0f)); };
        float lo20 = 1e9f, hi20 = 0.0f, lo10 = 1e9f, hi10 = 0.0f;
        int hiBear = 0;
        for (int b = 0; b < 72; ++b)
        {
            const float br = glm::radians(5.0f * b);
            const float r20 = skyglowRatioAt(br, std::sin(glm::radians(20.0f)));
            const float r10 = skyglowRatioAt(br, std::sin(glm::radians(10.0f)));
            lo20 = std::min(lo20, r20); hi20 = std::max(hi20, r20);
            lo10 = std::min(lo10, r10);
            if (r10 > hi10) { hi10 = r10; hiBear = 5 * b; }
        }
        json dj = json::array();
        for (int i = 0; i < kNumLightSectors; ++i) dj.push_back(skyglowDEased[i] * skyglowGain);
        j["sky_quality"] = {
            {"zenith_mag", mag(skyglowRatioAt(0.0f, 1.0f))},
            {"zenith_ratio", skyglowZEased * skyglowGain},
            {"target_zenith_mag", mag(skyglowZ * skyglowGain)},
            {"el20_mag_darkest", mag(lo20)}, {"el20_mag_brightest", mag(hi20)},
            {"el10_mag_darkest", mag(lo10)}, {"el10_mag_brightest", mag(hi10)}, {"el10_brightest_bearing_deg", hiBear},
            {"nelm_zenith", starNelmZenith},
            {"dome_d", dj}, {"gain", skyglowGain},
            {"sources_used", skyglowSourcesUsed}, {"compute_ms", skyglowMs}};
    }

    json ko = json::array();
    for (int i = 0; i < debugToggleTableSize(); ++i)
    {
        uint32_t bit;
        const char *label, *key;
        if (debugToggleAt(i, bit, label, key) && (debugDisableMask & bit))
            ko.push_back(key);
    }
    if (debugDisableMask & 262144u)
        ko.push_back("potato_sky");
    if (debugDisableMask & 524288u)
        ko.push_back("lite_sky");
    // The compact visible list's length (last frame's header): satellites + stars' share + city light
    // sprites (city_sprites.comp appends after sat_flare.comp).
    const double tK0 = harness::nowS();
    j["kessler"] = kesslerStateJson();
    const double tK1 = harness::nowS();
    j["launches"] = launchStateJson();
    j["nlc"] = nlcStateJson();
    j["plume_shell"] = {{"on", plumeShellOn}, {"any", plumeShellAny}, {"band_mask", plumeShellBandMask},
                        {"ribbons", plumeShellRibbonsDrawn}, {"max_tau_0", plumeShellMaxTau[0]},
                        {"max_tau_1", plumeShellMaxTau[1]}, {"half_km_0", plumeShellHalfKm[0]},
                        {"half_km_1", plumeShellHalfKm[1]}, {"build_ms", plumeShellBuildMs}};
    const double tK2 = harness::nowS();
    j["state_ms"] = {{"kessler", (tK1 - tK0) * 1000.0}, {"launches", (tK2 - tK1) * 1000.0}};
    j["satellites"] = {{"visible_count", visibleCount}, {"active_count", activeSatCount},
                       {"lamp_groups", phoneCityGroups_},
                       // a phone's composite now: its kind (0 nothing, 1 the aurora's, 2 full), the plumes' and dust's Gaussians in
                       // the view, the share of the screen under them; the engine lights' share
                       {"composite", phoneCompositeJson()},
                       {"clouds", phoneCloudsJson()},
                       {"plumes", phonePlumesJson()},
                       {"flames", phoneFxJson()},
                       // a phone's: the satellites with a shadow job, the mirrors with a beam and, with `gpu slots`, the places of the
                       // orbit pass's last frame, those with a satellite, whether they were moved together
                       {"shadow_jobs", satOccBack_ ? (int)satOccBack_[8] : -1},
                       {"beams", reflectBeamsMapped ? (int)static_cast<const GpuReflectBeams *>(reflectBeamsMapped)->beamCount : -1},
                       // the short dispatches: on, the pieces of the list, the orbit pass and sat_flare in the last frame
                       {"short", {phoneShort_.on ? 1 : 0, phoneShort_.nearPieces, phoneShort_.orbitPieces, phoneShort_.flarePieces}},
                       // the passes behind them: on, the pieces of the city lamps, of glare_cluster and of water_points
                       {"rest", {phoneShort_.rest ? 1 : 0, phoneShort_.cityPieces, phoneShort_.glarePieces, phoneShort_.waterPieces}},
                       // the streamed ground's: on, the bakes' pieces, their groups, tiles uploaded, the drawn ground's submits, the most groups in a
                       // frame since `gpu short`, the level being baked whole + 1 (0: none)
                       {"ground", {(uint32_t)phoneShort_.ground, phoneShort_.groundPieces, phoneShort_.groundGroups, phoneShort_.groundUploads, phoneShort_.groundDraws,
                                   phoneShort_.groundMost, (uint32_t)(tcBuild_ + 1)}},
                       {"sky_short", phoneSkyShort_},
                       // a fast clock: `gpu short`'s piece, guess, lists, fast; frames cut by the last lengths since then; the lengths expected (near list, visible)
                       {"fast_clock", {phoneShort_.piece, phoneShort_.guess ? 1 : 0, phoneShort_.lists ? 1 : 0, phoneShort_.fast ? 1 : 0, phoneShort_.guessed, nearExpect(), phoneList_.expect}},
                       // the lights mirrored in water: their points (some frames ago), pieces; then the pixels they cover, points with a number that is none,
                       // held back by the most a phone draws; the most of the four since `gpu short`; what the draw goes over (0: indirect), its ranges, lists
                       // longer than that, by how much at most
                       {"water", {phoneShort_.waterPieces > 0 ? phoneWater_.now.points : 0u, phoneShort_.waterPieces}},
                       {"water_size", {{"pixels", phoneWater_.now.pixels}, {"none", phoneWater_.now.none}, {"held", phoneWater_.now.held},
                                       {"most", {phoneWater_.most.points, phoneWater_.most.pixels, phoneWater_.most.none, phoneWater_.most.held}},
                                       {"draw", {phoneWater_.drawn, phoneWater_.ranges, phoneWater_.cut, phoneWater_.over}}}},
                       // the visible list: the length its pieces are for, the longest and the most entries a piece of glare_cluster and of water_points
                       // walked since `gpu short`
                       {"list", {phoneList_.most, phoneList_.longest, phoneList_.walked[0], phoneList_.walked[1]}},
                       // the list's draws: records they go over (0: indirect), ranges, pieces of the pass that puts out what is behind its end, lists longer
                       // than was drawn since `gpu short` (0!), by how much at most
                       {"draws", {phoneShort_.draws ? phoneList_.drawn : 0u, phoneList_.ranges, phoneList_.tailPieces, phoneList_.cut, phoneList_.over, phoneList_.capped, phoneList_.held, phoneList_.saved, phoneList_.doubt, phoneList_.why}},
                       // the Statistics window's rounds complete, begun anew, their pieces in the last frame that had some; the last rebake's pieces
                       {"stats_rounds", {phoneShort_.statsRounds, phoneShort_.statsDropped, phoneShort_.statsPieces, phoneShort_.rebakePieces}},
                       // the satellites' passes every second frame (the last resort): on, frames without them, a model that holds it off
                       {"cool", {phoneCool_.step, phoneCool_.fixed, phoneCool_.changes, auroraTab_.restedN, phoneCool_.medianMs}},
                       {"second_frame", {phoneRes_.halves() ? 1 : 0, phoneRes_.rested, meshesMove_ ? 1 : 0, phoneRes_.shows ? 1 : 0, phoneRes_.frames, phoneRes_.stopped}},
                       // `gpu short check=<n>`: rested frames looked at, satellites in them, those drawn over 0.5, 1 and 3 pixels off, the most, its distance (km), tan off
                       // the middle, which; and a page's pixel in those
                       {"rest_check", {phoneCheck_.frames, phoneCheck_.seen, phoneCheck_.over[0], phoneCheck_.over[1], phoneCheck_.over[2], phoneCheck_.most, phoneCheck_.mostRange / 1000.0,
                                       phoneCheck_.mostR, phoneCheck_.mostSat, ctx_ ? pxScale() * 1080.0f / (float)std::max(1u, std::min(ctx_->swapExtent.width, ctx_->swapExtent.height)) : 0.0f,
                                       phoneCheck_.out[0], phoneCheck_.out[1], phoneCheck_.out[2], phoneCheck_.outExt}},
                       // the draws over the lit ones: records gone over (0: the whole list), lit ones that came back, lists longer than was drawn (0!), by how much at most
                       {"lit_list", {phoneList_.shown, phoneList_.litNow, phoneList_.litCut, phoneList_.litLeft}},
                       {"listed", phoneList_.now},
                       {"near_list", {phoneNear_.use, phoneNear_.back && phoneNear_.use >= 0 ? phoneNear_.back[phoneNear_.use] : 0u, phoneNear_.made, phoneNear_.atOnce}},
                       // frames with the list's length known, bounded, with the whole roster; lists looked at afterwards, those cut short (0!)
                       {"near_room", {phoneShort_.frames[0], phoneShort_.frames[1], phoneShort_.frames[2], phoneShort_.looked, phoneShort_.missed}},
                       {"sat_frames", {satFresh_, satRests_}}, // frames the satellites were worked out in, and those that kept the last one's
                       {"near_records", {phoneShort_.records[0], phoneShort_.records[1], phoneShort_.records[2]}}, // besides it: launches, models, Kessler
                       // of that list those that can come into the picture: on, the list the visible one is made from (-1: the near list), satellites
                       // in it; since `gpu short` lists made, frames with one, without; the pass's own test of the picture was on
                       {"view_list", {phoneView_.on, phoneView_.last, phoneNear_.back && phoneView_.last >= 0 ? phoneNear_.back[20 + phoneView_.last] : 0u, phoneView_.made,
                                      phoneView_.frames[0], phoneView_.frames[1], phoneView_.culled ? 1 : 0}},
                       {"slots", {phoneSlots_.mode, phoneSlots_.places, phoneSlots_.filled, phoneSlots_.moved ? 1 : 0}},
                       // the mesh hand-off: the fade-in size (raised past the kMaxMeshInstances largest) and how many
                       // satellites were mesh-sized candidates last frame
                       {"mesh_fade_px", meshFadePx}, {"mesh_candidates", meshCandTotal},
                       // (2026-11-21) the models drawn as meshes in the last frame's scene pass (satellites, stations,
                       // rockets, pads): 0 under Potato or the sat_meshes knockout, > 0 on Planetarium beside a model
                       {"meshes_drawn", meshDrawn.size()},
                       // (2026-12-08) the Sun's shadow maps of the last frame's scene pass: layers drawn (heroes, at
                       // most 4; 0 with photometry.mesh_shadow_maps off) and the instance draws into them (a hero +
                       // the neighbours inside its frustum)
                       {"mesh_shadow_layers", meshRendererInit ? meshRenderer.shadowLayersLast() : 0u},
                       {"mesh_shadow_draws", meshRendererInit ? meshRenderer.shadowDrawsLast() : 0u},
                       // the models' G-buffer: its first pixel on the screen and its size (a phone's covers only the
                       // models), and how often it was made anew
                       {"mesh_gbuf", {meshRenderer.gbufWindow().x, meshRenderer.gbufWindow().y, meshRenderer.gbufWindow().z, meshRenderer.gbufWindow().w}},
                       // (phones) the shadow maps' layers kept from an earlier frame, and drawn, since the start
                       {"mesh_shadow_kept", {meshRenderer.shadowKeptDrawn().x, meshRenderer.shadowKeptDrawn().y}},
                       {"mesh_gbuf_builds", meshRenderer.gbufBuilds()},
                       {"mesh_glint_search", phoneGlintsJson()},
                       // close-range positions (2026-11-21): the satellites the GPU listed within near_radius_m of the
                       // eye last frame, and how many the CPU placed in double for this frame's dispatch
                       {"near_listed", nearCandTotal}, {"near_exact", nearExactUsed}, {"near_radius_m", nearRadiusM},
                       {"peak_magnitude", peakMagnitude}};
    if (glowMapped)
    {
        // The sky glow: the strongest bin's summed flux (displayed effectFlare; the glow starts at 300).
        const GpuGlowBuf *gb = static_cast<const GpuGlowBuf *>(glowMapped);
        uint32_t mx = 0, lit = 0;
        for (int i = 0; i < kGlowBins; ++i)
        {
            mx = std::max(mx, gb->bins[i]);
            lit += gb->bins[i] > 300u;
        }
        j["satellites"]["sky_glow_max_bin_flux"] = mx;
        j["satellites"]["sky_glow_bins_lit"] = lit;
    }
    j["render"] = {{"preset", kGraphicsPresetNames[(int)graphicsPreset]},
                   {"knockout_mask", debugDisableMask},
                   {"ui_theme", kUiThemeKeys[(int)Pal::current]},
                   {"ui_night_filter", UIRenderer::colorFilter()},
                   {"knockouts", ko},
                   {"render_scale", renderScale},
                   {"render_scale_now", renderScaleNow},              // what this frame renders at (the orbit render scale)
                   {"clouds_follow_now", computeFollowsNow},
                   {"orbit_render_scale_active", orbitScaleLatched},
                   {"dynamic_resolution", dynResEnabled},
                   {"sky_taa_used", skyTaaUsedThisFrame},
                   {"full_sky_deferred", fullSkyDeferred},
                   {"full_sky_pipeline", skyBgPipeline != VK_NULL_HANDLE},
                   {"boot_choice", bootChoiceMode},
                   {"ask_graphics_mode", askGraphicsModeOnStartup},
                   {"width", ctx_ ? ctx_->swapExtent.width : 0},
                   {"height", ctx_ ? ctx_->swapExtent.height : 0},
                   {"ui_visible", uiVisible},
                   {"ui_scale", uiScale},
                   {"phone", phone::active() ? phoneState() : json()},
                   {"lite", liteMode ? json{{"switches", phoneProtoOn()}, {"clouds", phoneCloudsJson()}, {"plumes", phonePlumesJson()}} : json()},
                   {"ui_scale_setting", uiScaleUser},
                   {"ui_scale_auto", uiScaleAuto},
                   {"ui_dpi_scale", uiDpiScale}};

    // The Info window's subject; fate = a roster satellite's now (rosterFateAt: 0 working, 1 dead, 2 destroyed,
    // 3 re-entered, 4+ not launched / retired), -1 = none.
    j["info_window"] = {{"open", infoChrome.open}, {"sat", viewerSatIndex},
                        {"fate", viewerSatIndex >= 0 && viewerSatIndex < (int)activeSatCount
                                     ? rosterFateAt((uint32_t)viewerSatIndex, (double)simDayJ2000 * 86400.0 + simSecInDay)
                                     : -1}};
    json sel = json::object();
    if (selectedSatIndex >= 0 && selectedSatIndex < (int)satOrbits.size())
    {
        const SatOrbit &o = satOrbits[selectedSatIndex];
        sel["sat"] = selectedSatIndex;
        sel["type"] = o.typeIdx < satTypes.size() ? satTypes[o.typeIdx].name : std::string("transient");
        // The selection panel's two text lines as drawn (formatSelectedSatInfo), and the info window's subject.
        sel["panel_lines"] = {std::string(selInfoLine[0]), std::string(selInfoLine[1])};
        sel["viewer_sat"] = viewerSatIndex;
        // The panel's magnitude line (updateSelectedPhotometry) and the Info window's SKY POSITION / BRIGHTNESS values
        // (updateViewerObserverInfo, when the window shows the selection): both describe the observer, the camera
        // while following (2026-10-28).
        sel["mag_line"] = std::string(selPhotLine[0]);
        if (viewerSatIndex == selectedSatIndex)
        {
            sel["viewer_sky"] = {std::string(viewerObsValue[0]), std::string(viewerObsValue[1]),
                                 std::string(viewerObsValue[2]), std::string(viewerObsValue[3])};
            sel["viewer_mag"] = std::string(viewerPhotValue[0]);
        }
        sel["info_open"] = infoChrome.open;
        if (selIsTransient())
            sel["transient"] = {{"kind", (int)selTransientCur.kind}, {"label", transientLabel()},
                                {"alt_km", (glm::length(selTransientCur.pos) - satphot::kEarthRadiusM) / 1000.0},
                                {"speed_kms", glm::length(selTransientCur.vel) / 1000.0}};
        if (o.constIdx < constellations.size())
        {
            sel["constellation"] = constellations[o.constIdx].name;
            sel["n"] = selectedSatIndex - (int)constellations[o.constIdx].orbitStart;
        }
        if (const ConstMember *m = rosterMember((uint32_t)selectedSatIndex)) // a List member (the GEO belt)
        {
            sel["member"] = {{"name", m->name}, {"operator", m->operatorName}, {"class", m->cls}, {"purpose", m->purpose}};
            if (m->geo)
            {
                // Its sub-satellite longitude now (the slot it is drawn at), from the CPU evaluator.
                const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
                const glm::dvec3 p = satOrbitStateAt(orbitElemsOf(o), t).posEci;
                double lon = glm::degrees(std::atan2(p.y, p.x) - earthRotationAngle(t));
                lon = std::fmod(lon + 540.0, 360.0) - 180.0;
                sel["member"]["slot_lon_deg"] = m->lonDeg;
                sel["member"]["lon_now_deg"] = lon;
                sel["member"]["lat_now_deg"] = glm::degrees(std::asin(p.z / glm::length(p)));
            }
        }
        updateSelectedSkyDir();
        sel["az_deg"] = azDegOf(selSkyDirCpu);
        sel["el_deg"] = elDegOf(selSkyDirCpu);
        sel["above_earth"] = selAboveEarth;
        sel["track"] = trackActive; // the camera lock below `camera.tracking`, on the satellite it follows
        if (o.formation) // formation ring member: where it is relative to its cluster centre, now
        {
            const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
            SatOrbitElems ce = orbitElemsOf(o);
            ce.formation = false;
            const SatOrbitState m = satOrbitStateAt(orbitElemsOf(o), t), c = satOrbitStateAt(ce, t);
            const glm::dvec3 d = m.posEci - c.posEci, rH = -c.nadir, vH = c.velocity;
            const glm::dvec3 hH = glm::normalize(glm::cross(rH, vH));
            sel["formation"] = {{"offset_m", {glm::dot(d, vH), glm::dot(d, hH), glm::dot(d, rH)}}, // along, cross, radial
                                {"dist_m", glm::length(d)}};
        }
        // The CPU photometry NOW from the camera (the eye, in follow mode too): magnitude, phase, and each lit lobe's
        // share — which surface makes the flare.
        if (o.typeIdx < satTypes.size() && satTypes[o.typeIdx].isModel())
        {
            const SatelliteType &type = satTypes[o.typeIdx];
            const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const double th = earthRotationAngle(t), ct = std::cos(th), st = std::sin(th);
            const glm::dvec3 obsEcef = obsEyeEcefD();
            SatPhotInputs in;
            in.sunDirEci = glm::dvec3(sunDirECI);
            in.obsEci = glm::dvec3(ct * obsEcef.x - st * obsEcef.y, st * obsEcef.x + ct * obsEcef.y, obsEcef.z);
            in.flareTiltRad = glm::radians((double)flareMitigationTiltDeg);
            const SatOrbitElems e = orbitElemsOf(o);
            if (attUsesGroundSite(type.groups))
            {
                in.hasSiteIdeal = true;
                in.siteIdeal = satGroundSiteIdeal(groundSiteAim(), e, (uint32_t)selectedSatIndex, t, in.sunDirEci).ideal;
            }
            const SatPhotResult pr = evalSatPhotometry(type.groups, type.lobes, e, t, in, nullptr,
                                                       satOcclusionForType(type) ? &type.occlusion : nullptr);
            const double bare = satOcclusionForType(type) ? evalSatPhotometry(type.groups, type.lobes, e, t, in).flareUnits : pr.flareUnits;
            json p = {{"mag", std::isfinite(pr.magnitude) ? pr.magnitude : 99.0},
                      {"past_own_parts", bare > 0.0 ? pr.flareUnits / bare : 1.0}, // the share of its light its own parts leave
                      {"range_m", pr.rangeM},
                      {"phase_deg", glm::degrees(pr.phaseAngleRad)},
                      {"lit", pr.litFactor},
                      {"i_sun", pr.intensitySun},
                      {"i_earth", pr.intensityEarth},
                      {"dominant_lobe", pr.dominantLobe},
                      {"flare_units", pr.flareUnits * brightnessScale},
                      {"unfold", satUnfoldAt(e, t)},
                      {"rest_joints", e.restJoints},
                      {"rest_ease", satRestEaseAt(e, t)}, // 0 open book .. 1 the law (rest_joints false: 1)
                      {"rest_ease_t0", e.restEaseT0},     // when a raising member leaves the open book (0: never)
                      // (2026-12-10) the evaluator's inputs, for SatModelTool --pass (a pass replayed off-line)
                      {"t_j2000", t},
                      {"pos_eci_m", {pr.orbit.posEci.x, pr.orbit.posEci.y, pr.orbit.posEci.z}},
                      {"vel_eci_mps", {pr.orbit.velEci.x, pr.orbit.velEci.y, pr.orbit.velEci.z}},
                      {"obs_eci_m", {in.obsEci.x, in.obsEci.y, in.obsEci.z}}};
            AttGeometry geo;
            geo.nadir = pr.orbit.nadir;
            geo.velocity = pr.orbit.velocity;
            geo.radiusM = glm::length(pr.orbit.posEci);
            geo.sun = in.sunDirEci;
            geo.siteIdeal = in.hasSiteIdeal ? in.siteIdeal : geo.nadir;
            geo.tumbleAngle = pr.orbit.tumbleAngle;
            geo.tumbleAxis = e.tumbleAxis;
            geo.forceTumble = e.forceTumble;
            satDeadAttitude(e, t, geo);
        geo.jointsRest = e.restJoints;
            geo.restEase = satRestEaseAt(e, t);
            geo.flareTiltRad = in.flareTiltRad;
            geo.fixW = satAttOverride(e, t, geo.fixR);
            const std::vector<GroupPose> poses = evalGroupPoses(type.groups, geo, false);
            const glm::dvec3 s = in.sunDirEci, ob = glm::normalize(in.obsEci - pr.orbit.posEci);
            const double sh = glm::dot(s, glm::normalize(s + ob));
            p["s_dot_h"] = sh;
            // (2026-12-15) the root group's body axes in ECI (columns of its pose): the attitude itself, so a step
            // between two instants is measurable (a dead satellite's continuity, issue_20261215_200601)
            if (!poses.empty())
                p["root_axes"] = {{poses[0].R[0].x, poses[0].R[0].y, poses[0].R[0].z},
                                  {poses[0].R[1].x, poses[0].R[1].y, poses[0].R[1].z},
                                  {poses[0].R[2].x, poses[0].R[2].y, poses[0].R[2].z}};
            {
                json gx = json::array(); // every group's body x axis (a joint's turn shows against the root's)
                for (const GroupPose &gp : poses)
                    gx.push_back({gp.R[0].x, gp.R[0].y, gp.R[0].z});
                p["group_x"] = gx;
            }
            json lobes = json::array();
            for (int li = 0; li < (int)type.lobes.size(); ++li)
            {
                const GpuSatLobe &L = type.lobes[li];
                const glm::dvec3 n = satLobeNormalPosed(type.lobes, type.groups, poses, li);
                const double I = satLobeIntensitySun(n, L.area, L.diffArea, L.albedoD, L.f0, L.alpha2Mat, satLobeBeckmann(L), s,
                                                     ob, L.transmission, satLobeMinnaert(L));
                const double ns = glm::dot(n, s), no = glm::dot(n, ob);
                const double Id = no <= 0.0 ? 0.0
                                  : ns > 0.0 ? satLobeIntensitySun(n, 0.0, L.diffArea, L.albedoD, 0.0, L.alpha2Mat,
                                                                   satLobeBeckmann(L), s, ob, 0.0, satLobeMinnaert(L))
                                             : L.transmission / glm::pi<double>() * L.diffArea * (-ns) * no;
                if (I <= 0.0)
                    continue;
                lobes.push_back({{"i", li}, {"I", I}, {"I_diffuse", Id}, {"area", L.area}, {"f0", L.f0},
                                 {"alpha", std::sqrt(L.alpha2Mat)}, {"group", L.group},
                                 {"n_s", glm::dot(n, s)}, {"n_o", glm::dot(n, ob)}});
            }
            p["lobes"] = lobes;
            if (o.formation)
            {
                int fn = 0;
                const double fm = formationMagnitude(selectedSatIndex, in, t, fn);
                p["formation"] = {{"mag", std::isfinite(fm) ? fm : 99.0}, {"members", fn},
                                  {"merge_factor", formationMergeFactor(o, selectedSatIndex, pr.rangeM)}};
            }
            sel["photometry"] = p;
        }
        if (selParityValid) // the GPU-vs-CPU check (updateSelectedPhotometry): magnitude gap and both ranges
            sel["parity"] = {{"dmag", selParityDmag},
                             {"range_gpu_m", selParityRangeGpuM},
                             {"range_cpu_m", selParityRangeCpuM}};
        // (2026-11-21) where the GPU drew the selection against where the CPU puts it, same eye and instant, degrees
        if (selGpuDirErrValid)
            sel["gpu_dir_err_deg"] = selGpuDirErrDeg;
        // (2026-10-22) The selection's FINAL visible record as sat_flare.comp wrote it (last frame): the displayed
        // effectFlare its point, bloom and glare read, its sprite size, the point-like glare value, and the raw flux.
        if (pickedVisibleMapped)
        {
            const auto *h = static_cast<const GpuSatListHeader *>(pickedVisibleMapped);
            if (h->selectedFound)
                sel["gpu_record"] = {{"display_flare", h->selected.flareIntensity},
                                     {"sprite_px", h->selected.angularSize},
                                     {"glare_flare", h->selected.meshPx},
                                     {"raw_flux", h->selectedRawFlux},
                                     // the magnitude its point is drawn at (pointPsf's argument; stars: star_record.drawn_mag)
                                     {"drawn_mag", 6.0 - 2.5 * std::log10(std::max((double)h->selected.flareIntensity, 1e-30) / 0.008) +
                                                       (double)satDisplayGainMag()}};
        }
        // Its screen position (px, top-left origin) and, when its mesh is drawn, the hand-off: the mesh fade, the
        // sprite's keep (1 - spriteGone), the glare keep, its size in px, and where the sprite (point, bloom,
        // point-like glare) is placed — the Sun's image in its dominant lobe, weighted by the lobe's specular share.
        if (ctx_)
        {
            const float W = (float)ctx_->swapExtent.width, H = (float)ctx_->swapExtent.height;
            float sx = 0.0f, sy = 0.0f;
            if (projectSkyDirToScreen(selSkyDirCpu, W, H, sx, sy))
                sel["screen_px"] = {sx, sy};
            if (selMeshDbg.drawn)
            {
                json m = {{"fade", selMeshDbg.fade}, {"keep", selMeshDbg.keep}, {"glare_keep", selMeshDbg.glareKeep},
                          {"px", selMeshDbg.px}, {"glint_w", selMeshDbg.glintW},
                          {"glint_share", selMeshDbg.glintShare}};
                if (projectSkyDirToScreen(selMeshDbg.centreEnu, W, H, sx, sy))
                    m["centre_px"] = {sx, sy};
                if (projectSkyDirToScreen(selMeshDbg.spriteEnu, W, H, sx, sy))
                    m["sprite_px"] = {sx, sy};
                sel["mesh"] = m;
            }
        }
    }
    // The main view's mesh glints (glare_find.comp -> glare_finalize.comp, last frame's copy): where each mesh glare
    // is drawn, in px, with its light (effectFlare) and range (m). Emitted even without a selection so multi-sat
    // glare tests can verify spatial consistency across every resolved mesh in frame (glare_track.py reads this).
    if (ctx_ && glintReadValidSlot[ctx_->frameSlot] && glintReadMapped)
    {
        const float W = (float)ctx_->swapExtent.width, H = (float)ctx_->swapExtent.height;
        const GpuGlintList &gl = *static_cast<const GpuGlintList *>(glintReadMapped);
        json arr = json::array();
        for (uint32_t i = 0; i < std::min(gl.count, kMaxGlints); ++i)
            arr.push_back({{"px", {gl.pos[i].x * W, gl.pos[i].y * H}},
                           {"flare", gl.pos[i].z},
                           {"range_m", gl.pos[i].w}});
        sel["glints"] = arr;
    }
    if (selectedPlanetIndex >= 0)
        sel["planet"] = planetBodyName(selectedPlanetIndex);
    if (selectedPlanetIndex >= 0)
    {
        nlohmann::json lines = nlohmann::json::array();
        for (const auto &l : planetInfoLine)
            if (l[0])
                lines.push_back(l);
        sel["planet_lines"] = lines;
    }
    if (selectedCometIndex >= 0 && selectedCometIndex < (int)comets_.size())
        sel["comet"] = comets_[selectedCometIndex].name;
    if (selectedStarIndex >= 0)
    {
        sel["star"] = starDisplayName(selectedStarIndex);
        nlohmann::json lines = nlohmann::json::array();
        for (const auto &l : starInfoLine)
            if (l[0])
                lines.push_back(std::string(l));
        sel["star_lines"] = lines;
        // Its record as updateStars() wrote it this frame: the intensity star_point draws (10^(-0.4 m) units) and the
        // magnitude that is (comparable with a satellite's gpu_record.drawn_mag).
        if (starMapped && (uint32_t)selectedStarIndex < starDrawCount)
        {
            const float I = static_cast<const GpuSatVisible *>(starMapped)[selectedStarIndex].flareIntensity;
            sel["star_record"] = {{"intensity", I}, {"drawn_mag", I > 0.0f ? -2.5 * std::log10((double)I) : 99.0}};
        }
    }
    if (selectedMoonBase >= 0 && selectedMoonBase < (int)lunarBases_.size())
    {
        sel["moonbase"] = lunarBases_[(size_t)selectedMoonBase].name;
        nlohmann::json lines = nlohmann::json::array();
        for (const auto &l : moonBaseInfoLine)
            if (l[0])
                lines.push_back(std::string(l));
        sel["moonbase_lines"] = lines;
    }
    // The Moon itself (2026-12-15): its panel's lines, the drawn disc's place and size, the Track lock.
    if (selectedMoon)
    {
        sel["moon"] = true;
        nlohmann::json lines = nlohmann::json::array();
        for (const auto &l : moonInfoLine)
            if (l[0])
                lines.push_back(std::string(l));
        sel["moon_lines"] = lines;
        glm::vec3 d;
        sel["moon_visible"] = moonDrawnEnu(d);
        sel["az_deg"] = azDegOf(d);
        sel["el_deg"] = elDegOf(d);
        if (ctx_)
        {
            const float W = (float)ctx_->swapExtent.width, H = (float)ctx_->swapExtent.height;
            float sx = 0.0f, sy = 0.0f;
            const bool on = projectSkyDirToScreen(d, W, H, sx, sy);
            sel["moon_screen"] = on ? nlohmann::json::array({sx, sy}) : nlohmann::json();
            sel["moon_disc_px"] = moonDiscPx(H);
        }
        sel["track"] = trackActive;
    }
    j["selection"] = sel;
    j["planets"] = planetsJson();
    // The v2 march's rate this frame: sparse (1 pixel in 4), full, half (checkerboard) or adaptive.
    j["clouds_v2"] = {{"rate", cv2AdaptiveNow ? "adaptive" : cv2HalfRateNow ? "half" : cv2FullRateNow ? "full" : cv2FullResHeldNow ? "sparse held" : "sparse"},
                      {"still_frames", cv2StillFrames}, {"eye_still_frames", cv2EyeStillFrames}, {"history_valid", cv2HistoryValid}, {"cdc_active", cv2CdcActive}, {"orbit_block", cv2OrbitBlockNow}, {"orbit_gate", {{"on", cv2OrbitGate > 0.5f}, {"turn_px", cv2OrbitTurnPxNow}, {"debt_px", cv2OrbitDebtPx}, {"over", cv2OrbitOver}, {"still_frames", cv2OrbitStillFrames}, {"still_s", cv2OrbitStillS}, {"since_jump_frames", cv2OrbitSinceJumpFrames}, {"since_jump_s", cv2OrbitSinceJumpS}, {"since_zoom_frames", cv2OrbitSinceZoomFrames}, {"turn_load", cv2OrbitTurnLoad}, {"accum_now", cv2OrbitAccumNow}}}, {"sparse_block_now", cv2SparseBlockNow}, {"smooth_tiles_now", cv2SmoothNow},
                      {"march_stages", {{"on", cv2StagedNow}, {"rounds", cv2RayRoundsNow}, {"chunks", cv2RayUsed[0]}, {"lit", cv2RayUsed[1]}, {"probe", cv2RayUsed[2]},
                                        {"short", {cv2RayShort[0], cv2RayShort[1], cv2RayShort[2]}}, {"short_frames", cv2RayShortFrames}, {"chunks_per_ray", cv2RayPer[0][0]}, {"chunks_per_ray_b", cv2RayPer[1][0]}, {"mb", (double)cv2RayBytes / 1048576.0}, {"want_mb", (double)cv2RayWantBytes / 1048576.0}}},
                      {"sparse_block_now", cv2SparseBlockNow}, {"cdc_slow_frames", cv2CdcSlowFrames}, {"cdc_epoch", cv2CdcEpoch},
                      {"sun_cloud_t", sunCloudTEased}, {"fast_lod", cv2FastLodNow},
                      {"shape_frame", cv2ShapeFrame}};   // review 22: the Sun disc's cloud transmittance
    // The Sun transmittance volume (S3, cloud_lightning.glsl cv2Stv): each level's fill frames, cell and lattice, the knots'
    // height range, on / catch-up (the UBO as written for last frame's bake).
    {
        const GpuCloudV2Params *pp = (const GpuCloudV2Params *)cv2ParamsMapped;
        auto v4 = [](const glm::vec4 &v) { return json::array({v.x, v.y, v.z, v.w}); };
        json sv = {{"on", cv2StvOnNow}, {"key", cv2StvKeyUsed}, {"frames", {cv2StvFrames[0], cv2StvFrames[1], cv2StvFrames[2], cv2StvFrames[3]}},
                   {"boost", cv2StvBoost}, {"terrain_frame_x", terrainFrameMapped ? terrainFrameMapped[0] : -1.0f},
                   {"terrain_sun_map", cv2TshOnNow}, {"land_near", tshLandNear_}};
        if (pp)
            sv["ubo"] = {v4(pp->stvL0), v4(pp->stvL1), v4(pp->stvL2), v4(pp->stvL3), v4(pp->stvH), v4(pp->stvV), v4(pp->stvS), v4(pp->stvB)};
        // Its contents per level (2026-10-23): the share of stamped values and their mean transmittance, overall and in
        // the lower / upper half of the knots (one bulk copy out of the uncached mapped buffer).
        // Only on request (`state sun_volume=1`, 2026-10-25): the copy reads ~12 MB of device-local memory across the bus
        // after a drain, ~0.5 s, and every `state` and `capture` sidecar paid it.
        if (cv2FlashRealMapped && harnessStateStv_)
        {
            ctx_->drainFrames(); // (the volume lives in the GPU's own buffer: no frame may be writing it)
            std::vector<uint32_t> buf((size_t)(4 * kCv2StvLevelBytes / 4));
            std::memcpy(buf.data(), (const char *)cv2FlashRealMapped + kCv2StvOffset, (size_t)(4 * kCv2StvLevelBytes));
            json lvls = json::array();
            const size_t perLv = (size_t)(kCv2StvLevelBytes / 4);
            for (int lv = 0; lv < 4; ++lv)
            {
                double sum = 0.0, lo = 0.0, hi = 0.0;
                size_t n = 0, nLo = 0, nHi = 0;
                for (size_t i = 0; i < perLv; ++i)
                {
                    const uint32_t b = buf[lv * perLv + i];
                    if ((b >> 23) != 0x7Fu)
                        continue;
                    const double T = (double)(b & 1023u) / 1023.0;
                    sum += T; ++n;
                    if ((i % 48) < 24) { lo += T; ++nLo; } else { hi += T; ++nHi; }
                }
                lvls.push_back({{"valid", (double)n / (double)perLv}, {"t_mean", n ? sum / n : -1.0},
                                {"t_low_knots", nLo ? lo / nLo : -1.0}, {"t_high_knots", nHi ? hi / nHi : -1.0}});
            }
            sv["levels"] = lvls;
        }
        j["clouds_v2"]["sun_volume"] = sv;
    }
    // Field evaluations last frame by caller (only shaders built with -DCV2_EVAL_COUNT add to them; all 0 otherwise).
    if (cv2FlashMapped)
    {
        const uint32_t *ec = (const uint32_t *)((const char *)cv2FlashMapped + kCv2EvalCountOffset);
        static const char *kNames[31] = {"march_rays", "view_coarse", "view_fine", "light_steps", "light_far", "sky_probe",
                                         "beam_occl", "lit_samples", "spare8", "spare9", "spare10",
                                         "rain_map", "flash_probes", "eye_marches", "spare14", "cdc_skipped",
                                         "cdc_baked", "cdc_refused", "cdc_missed", "cdc_missed_od_x1e4",
                                         "miss_l0", "miss_l1", "miss_l2", "miss_l3", "miss_l4", "miss_l5", "miss_l6", "miss_l7",
                                         "miss_dense", "spare29", "spare30"};
        json ej;
        uint64_t total = 0;
        for (int i = 0; i < 31; ++i) {
            ej[kNames[i]] = ec[i];
            if (i != 0 && i != 7 && i < 15) total += ec[i];
        }
        ej["cdc_bake_field_evals"] = (uint64_t)std::min(ec[16], (uint32_t)std::max(cv2CdcBudget, 0.0f)) * 9u;
        ej["field_evals_total"] = total;
        j["clouds_v2"]["eval_count"] = ej;
    }
    {
        static const char *kPass[kCv2PassStamps - 1] = {"lut_far", "lightning", "sun_horizon", "froxels", "sky_ap",
                                                        "layer_map", "tiles", "march_walk", "march_light", "march_shade", "march_b", "resolve_copy",
                                                        "composite", "plume_shell"};
        json pm, pr;
        for (uint32_t i = 0; i + 1 < kCv2PassStamps; ++i) { pm[kPass[i]] = cv2PassMsEased[i]; pr[kPass[i]] = cv2PassMsRaw[i]; }
        // (march_a: the march whole, the staged march's three passes together; the one shader is all in march_shade)
        pm["march_a"] = cv2PassMsEased[7] + cv2PassMsEased[8] + cv2PassMsEased[9];
        pr["march_a"] = cv2PassMsRaw[7] + cv2PassMsRaw[8] + cv2PassMsRaw[9];
        j["clouds_v2"]["pass_ms"] = pm;
        j["clouds_v2"]["pass_ms_raw"] = pr;
    }
    // Rain at the eye (2026-10-04, the particles): what was drawn last frame, and the light and rain map the lightning
    // pass wrote (the previous frame's).
    {
        json rn = {{"mode", rainModeLastFrame == 1 ? "rain" : rainModeLastFrame == 2 ? "diamond_dust" : "none"},
                   {"instances", rainInstancesLastFrame}, {"levels", rainLevelsLastFrame},
                   // the temperature model (SatelliteSimCloudsV2.cpp): at the eye (the particles) and 500 m over the
                   // ground under it (the shafts seen at a distance); the beams' light at the eye (Suns)
                   {"eye_temp_c", cv2EyeTempC}, {"shaft_temp_c", cv2ShaftTempC},
                   {"beam_eye_irr_suns", cv2BeamEyeIrr},
                   {"beam_eye_dir_enu", {cv2BeamEyeDir.x, cv2BeamEyeDir.y, cv2BeamEyeDir.z}}};
        if (cv2FlashMapped)
        {
            const char *base = (const char *)cv2FlashMapped;
            const float *wg = (const float *)(base + kCv2RainMapOffset - 16 - 80);
            const float *map = (const float *)(base + kCv2RainMapOffset);
            const float *lt = (const float *)(base + kCv2RainLightOffset);
            const int n = 32, c = n / 2;
            rn["rate_eye"] = 0.25f * (map[(c - 1) * n + c - 1] + map[(c - 1) * n + c] + map[c * n + c - 1] + map[c * n + c]);
            rn["rate_near_max"] = std::max(std::max(wg[0], wg[1]), std::max(wg[2], wg[3]));
            int best = 0;
            for (int i = 1; i < n * n; ++i)
                if (map[i] > map[best]) best = i;
            rn["max_at_en_m"] = {((best % n) - c + 0.5f) * 40.0f, ((best / n) - c + 0.5f) * 40.0f};   // kCv2RainCellM
            rn["key"] = {lt[0], lt[1], lt[2]};
            rn["key_is_moon"] = lt[3] > 0.5f;
            rn["key_dir_enu"] = {lt[4], lt[5], lt[6]};
            rn["liquid_share"] = lt[7];
            rn["ambient"] = {lt[8], lt[9], lt[10]};
            rn["tau_up"] = lt[11];
            rn["wind_mps"] = {rainWindNow.x, rainWindNow.y};
            rn["fall_speed_ref"] = rainFallRefNow;
            rn["rate_eased"] = rainRateEased;
            // The surface wind (2026-10-23, SatelliteSimRain.cpp surfaceWindAt): the target before easing, its parts,
            // the gust fronts' envelope and the storm proximity.
            rn["surface_wind"] = {{"v_mps", {surfaceWindNow_.v.x, surfaceWindNow_.v.y}},
                                  {"speed_mps", glm::length(surfaceWindNow_.v)},
                                  {"base_mps", {surfaceWindNow_.base.x, surfaceWindNow_.base.y}},
                                  {"outflow_mps", {surfaceWindNow_.outflow.x, surfaceWindNow_.outflow.y}},
                                  {"gust", surfaceWindNow_.gust}, {"gusts_active", surfaceWindNow_.gustsActive},
                                  {"storm", surfaceWindNow_.storm},
                                  {"cyclone_mps", {surfaceWindNow_.cyclone.x, surfaceWindNow_.cyclone.y}},
                                  {"cyclone_vmax_mps", surfaceWindNow_.cycloneVmax}};
            rn["drop_persistence_ms"] = cv2DropPersistMs;
        }
        j["clouds_v2"]["rain"] = rn;
    }
    const double tW0 = harness::nowS();
    {   // Weather events (SatelliteSimWeather.cpp): the storm objects' towers this frame.
        json w;
        w["storm_objects"] = stormObjects;
        w["towers"] = stormStats.towers;
        w["bins"] = stormStats.bins;
        w["entries"] = stormStats.entries;
        w["truncated"] = stormStats.truncated;
        w["lost"] = stormStats.lost;
        w["dropped"] = stormStats.dropped;
        w["env_bins"] = stormStats.envBins;
        w["env_entries"] = stormStats.envEntries;
        w["env_truncated"] = stormStats.envTruncated;
        w["env_lost"] = stormStats.envLost;
        w["volumes"] = stormVolJson();   // (SatelliteSimStormVol.cpp: model, cells, what the atlas still waits for)
        w["shields"] = stormStats.shields;
        w["shield_bins"] = stormStats.shieldBins;
        w["shield_entries"] = stormStats.shieldEntries;
        w["shield_truncated"] = stormStats.shieldTruncated;
        w["line_systems"] = stormStats.lineSystems;
        w["cyclones"] = stormStats.cyclones;
        w["tornadoes"] = (int)tornadoesNow.size();
        {   // The weather cube's re-bakes (2026-10-23): faces baked so far, frames that baked all six at once (time warp),
            // and each face's lag behind sim time now.
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            nlohmann::json lag = nlohmann::json::array();
            nlohmann::json rlag = nlohmann::json::array();
            for (double b : cv2WxBakedT) lag.push_back(b < -1e29 ? -1.0 : tNow - b);
            for (double b : cv2WxRectT) rlag.push_back(b < -1e29 ? -1.0 : tNow - b);
            w["cube"] = {{"rebakes", cv2WxRebakes}, {"all_six_bakes", cv2WxAllSixBakes}, {"face_lag_s", lag}, {"rect_lag_s", rlag},
                         {"one_face", cv2WxOneFace}, {"rect_bake", cv2WxRectBake}, {"rect_bakes", cv2WxRectBakes}, {"env_job_ms", stormEnvJobMs}, {"env_late", stormEnvLateCount}, {"tick_s", cv2WxTickS}, {"bake_ms", cv2WxBakeMs}, {"bake_faces", cv2WxLastBakeFaces}, {"bake_ms_per_face", cv2WxBakeMsPerFace}};
        }
        {   // Each tornado drawn: its funnel's base (the drawn cloud's, probed on the GPU) and the light on it.
            nlohmann::json tl = nlohmann::json::array();
            for (const TornadoNow &T : tornadoesNow)
            {
                const double lat = glm::degrees(std::asin(std::clamp(T.earthDir.z, -1.0, 1.0)));
                const double lon = glm::degrees(std::atan2(T.earthDir.y, T.earthDir.x));
                const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
                const double distKm = std::acos(std::clamp(glm::dot(up, T.earthDir), -1.0, 1.0)) * 6371.0;
                // (swirl_km: to the middle of the nearest mesocyclone's flow map; ground_m: what its foot stands on)
                double swirlKm = 1e9;
                for (const FlowVortex &v : cv2FlowVortices) swirlKm = std::min(swirlKm, std::acos(std::clamp(glm::dot(v.earth, T.earthDir), -1.0, 1.0)) * 6371.0);
                tl.push_back({{"storm", T.stormId}, {"swirl_km", swirlKm > 1e8 ? -1.0 : swirlKm}, {"ground_m", T.groundM}, {"cell", T.cell}, {"lat", lat}, {"lon", lon}, {"dist_km", distKm}, {"spout", T.spout},
                              {"radius_m", T.r0}, {"base_agl_m", T.baseAglM}, {"base_probed", T.baseProbed},
                              {"tau_above", T.tauAbove}, {"light_k", T.lightK}, {"present", T.present},
                              {"placement", T.placement == 1 ? "inner" : "outer"},
                              {"tower_km", T.placement == 1 ? T.towerKmIn : T.towerKm}, {"rc_km", T.rcKm},
                              {"found", tornadoProbes.count(T.stormId) ? tornadoProbes.at(T.stormId).c[T.placement].found : false},
                              {"found_outer", tornadoProbes.count(T.stormId) ? tornadoProbes.at(T.stormId).c[0].found : false},
                              {"found_inner", tornadoProbes.count(T.stormId) ? tornadoProbes.at(T.stormId).c[1].found : false}});
            }
            w["tornado_list"] = tl;
        }
        {   // Storm surge at the eye (CPU mirror of terrain_detail.glsl tdSurgeAt; the shelf from a 9-point ~85 km DEM mean).
            double peak = 0.0;
            const glm::dvec3 e = glm::normalize(glm::dvec3(obsDir));
            const double field = surgeAtDir(e, &peak);
            const double lat = glm::degrees(std::asin(std::clamp(e.z, -1.0, 1.0))), lon = glm::degrees(std::atan2(e.y, e.x));
            double hM = 0.0;
            for (int iy = -1; iy <= 1; ++iy)
                for (int ix = -1; ix <= 1; ++ix)
                    hM += launchsim::demElevCpu(lat + iy * 0.35, lon + ix * 0.35 / std::max(std::cos(glm::radians(lat)), 0.05)) / 9.0;
            const double shelf = 1.0 + (0.45 - 1.0) * glm::smoothstep(40.0, 500.0, hM);
            const double S = field * shelf;
            const double slope = std::clamp(hM / 40000.0, 2.5e-4, 0.02);
            const double kSdfMax = 4.0 * glm::pi<double>() * 6371000.0 / 4096.0;
            const double hDem = launchsim::demElevCpu(lat, lon);
            const double shift = std::min(S / slope, 0.7 * kSdfMax) * (1.0 - glm::smoothstep(30.0, 60.0, hDem));
            const double shore = launchsim::shoreDistCpu(lat, lon);
            w["surge_m"] = S;
            w["surge"] = {{"field_m", field}, {"shelf", shelf}, {"peak_m", peak}, {"plain_mean_m", hM},
                          {"flood_reach_m", shift}, {"shore_dist_m", shore}, {"dem_m", hDem},
                          {"flooded", S > 0.0 && shore + shift > 0.0 && shore < 0.0}, {"gain", stormSurge}};
        }
        w["cpu_ms"] = stormStats.cpuMs;
        w["cpu_ms_split"] = {{"catalog", stormStats.msCatalog}, {"tower_index", stormStats.msTowerIndex},
                             {"shields", stormStats.msShields}};
        {   // A checksum of what the GPU reads (towers, shields, both bin tables, the tower list, the cyclones): an
            // optimisation of the storm update must leave it unchanged at every sim time.
            uint64_t h = 1469598103934665603ull;
            auto mixB = [&h](const void *p, size_t n) {
                const unsigned char *b = static_cast<const unsigned char *>(p);
                for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 1099511628211ull;
            };
            mixB(stormGpuTowers.data(), stormGpuTowers.size() * sizeof(GpuStormTower));
            mixB(stormGpuShields.data(), stormGpuShields.size() * sizeof(GpuStormShield));
            mixB(stormTable.data(), stormTable.size() * sizeof(glm::uvec2));
            mixB(shieldTable.data(), shieldTable.size() * sizeof(glm::uvec2));
            if (stormMapped)
            {
                const uint32_t used = static_cast<const uint32_t *>(stormMapped)[2];
                std::vector<uint32_t> lst(std::min<uint32_t>(used, kStormListSize));
                std::memcpy(lst.data(), static_cast<const char *>(stormMapped) + kStormListOffset, lst.size() * 4);
                mixB(lst.data(), lst.size() * 4);
                std::vector<GpuStormCyclone> cy(kCycloneMax);
                std::memcpy(cy.data(), static_cast<const char *>(stormMapped) + kCyclonesOffset, cy.size() * sizeof(GpuStormCyclone));
                mixB(cy.data(), std::min<size_t>(stormCyclonesNow.size(), kCycloneMax) * sizeof(GpuStormCyclone));
            }
            char hx[24];
            std::snprintf(hx, sizeof hx, "%016llx", (unsigned long long)h);
            w["gpu_hash"] = hx;
            uint64_t he = 1469598103934665603ull;
            std::swap(h, he);
            finishStormEnvIndex(); // (a job left running at the last frame's end, stormEnvLate, writes this table)
            if (stormEnvLate)
            {
                stormEnvLate = false;
                stormEnvHoldFrame = true;
            }
            mixB(stormEnvTable.data(), stormEnvTable.size() * sizeof(glm::uvec2));
            std::snprintf(hx, sizeof hx, "%016llx", (unsigned long long)h);
            w["env_hash"] = hx;
        }
        if (stormCatalog)
        {
            const wx::Catalog::Stats cs = stormCatalog->stats();
            w["storms_alive"] = cs.stormsAlive;
            w["bins_cached"] = cs.binsCached;
            w["bin_build_ms_last"] = cs.buildMsLastCall;
        }
        w["nearest"] = stormNearestJson(8);
        j["weather"] = w;
    }
    j["state_ms"]["weather"] = (harness::nowS() - tW0) * 1000.0;
    json g;
    for (int b = 0; b < kGpuBuckets; ++b)
        g[kGpuBucketKeys[b]] = gpuMsRaw[b];
    g["total"] = gpuMsRawTotal;
    j["gpu_ms_last_frame"] = g;
    j["gpu_ms_smoothed_total"] = gpuMsTotalSmoothed;

    std::string gpu;
    if (ctx_)
    {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(ctx_->physicalDevice, &props);
        gpu = props.deviceName;
    }
#ifdef NDEBUG
    const char *cfg = "Release";
#else
    const char *cfg = "Debug";
#endif
    if (ambience_ && ambience_->loaded())
    {
        j["ambience"] = ambience_->stateJson();
        j["ambience"]["tonality"] = tonalityJson();
        if (audio_)
        {
            j["ambience"]["volumes"] = {{"master", audio_->getMasterVolume()},
                                        {"music", audio_->getMusicVolume()},
                                        {"sfx", audio_->getSfxVolume()},
                                        {"ambience", audio_->getAmbienceVolume()}};
            j["ambience"]["music"] = {{"track", audio_->trackIndex()},
                                      {"name", audio_->trackName(audio_->trackIndex())},
                                      {"tracks", audio_->trackCount()},
                                      {"paused", audio_->musicPaused()},
                                      {"gap_remaining_s", audio_->gapRemaining()},
                                      {"gap_s", audio_->musicGap()}};
        }
    }
    j["build"] = {{"version", APP_VERSION}, {"commit", APP_GIT_COMMIT}, {"config", cfg}, {"gpu", gpu}};
    j["hints"] = hintsStateJson(); // (`expect state.hints.seen 9,10,8`)
    j["events"] = eventWinStateJson(); // (`expect state.events.open true`)
    j["harness_frame"] = harnessRunner_ ? harnessRunner_->frame() : 0;
    j["state_ms"]["total"] = (harness::nowS() - tS0) * 1000.0;
    return j;
}

// ─── A snapshot record's view ─────────────────────────────────────────────────────────────────────
std::string SatelliteSim::harnessApplyViewRecord(const json &rec, bool applySettings, bool raw, bool driftDefault)
{
    if (applySettings && rec.contains("settings"))
    {
        // raw: as saved, past applySettingsJson's range guards (a value typed in dev mode: the reporter's
        // machine ran with it, so the replay does too).
        struct RawGuard
        {
            bool &f;
            ~RawGuard() { f = false; }
        } rawGuard{settingsRawImport_};
        settingsRawImport_ = raw;
        applySettingsJson(rec["settings"], true);
        // A patch that names display.play_intro_on_startup re-arms the intro, which then flies the
        // camera off (and resets the drift offset): a harness run never plays it.
        showIntro = false;
    }

    if (followActive)
        stopFollow();
    inertialStop(); // a recorded view replaces the lock to the stars (which would otherwise hold the old camera)
    stopTrack();
    const json &st = rec.at("sim_time");
    simDayJ2000 = st.at("day_j2000").get<int64_t>();
    simSecInDay = st.at("sec_in_day").get<double>();
    timePaused = true;

    const bool hasView = rec.contains("view");
    const json &ob = rec.at("observer");
    if (hasView)
    {
        const json &d = rec["view"]["obs_dir"];
        camSetEyeDir(glm::dvec3(d[0].get<float>(), d[1].get<float>(), d[2].get<float>()));
    }
    else
    {
        const float la = glm::radians(ob.at("lat_deg").get<float>());
        const float lo = glm::radians(ob.at("lon_deg").get<float>());
        camSetEyeDir(glm::dvec3(cosf(la) * cosf(lo), cosf(la) * sinf(lo), sinf(la)));
    }
    obsHeightOffset = ob.at("height_offset_m").get<float>();
    const json &cam = rec.at("camera");
    camera.fovYDeg = cam.at("fov_y_deg").get<float>();
    aimCameraAzEl(cam.at("az_deg").get<float>(), cam.at("el_deg").get<float>());

    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    double phase;
    std::string driftSrc;
    if (hasView && rec["view"].contains("cloud_drift_phase"))
    {
        cloudDriftRate = rec["view"].value("cloud_drift_rate", cloudDriftRate);
        phase = rec["view"]["cloud_drift_phase"].get<double>();
        driftSrc = "recorded";
    }
    else if (driftDefault)
    {
        phase = (double)cloudDriftRate * (t - kCloudDriftEpochS) + kCloudDriftPhaseDefault;
        driftSrc = "default offset (reconstructed)";
    }
    else
    {
        // The intro's offset, as if it ran at the snapshot's own time (see SatelliteSim.cpp's intro).
        phase = (double)kIntroCloudDriftRate * t;
        driftSrc = "intro offset (reconstructed)";
    }
    cloudDriftPhaseOffset = std::fmod(phase - (double)cloudDriftRate * (t - kCloudDriftEpochS),
                                      glm::two_pi<double>());

    obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
    updatePositions(t, 0.0f);
    return driftSrc;
}

// ─── Commands ─────────────────────────────────────────────────────────────────────────────────────
SAT_SELDOM Status SatelliteSim::harnessExec(harness::Active &a)
{
    // Time/observer/follow commands change what this frame's recordCompute will derive (Sun, Moon,
    // the ENU frame, terrain height). Derive it now as well, so a `state`, `camera look sun` or
    // capture sidecar in the same frame reports the new values rather than last frame's.
    // updatePositions is O(1) and has no per-call state, so a second call per frame is harmless.
    struct Refresh
    {
        SatelliteSim *s;
        const std::string &name;
        ~Refresh()
        {
            if (name == "time" || name == "observer" || name == "follow" || name == "beams")
            {
                s->obsTerrainH = s->cpuTerrainHeightM(s->obsLatDeg, s->obsLonDeg);
                s->updatePositions((double)s->simDayJ2000 * 86400.0 + s->simSecInDay, 0.0f);
            }
        }
    } refresh{this, a.cmd.name};
    const harness::Command &c = a.cmd;
    const std::string &n = c.name;
    json &r = a.result;
    auto pos = [&](size_t i) -> std::string { return i < c.pos.size() ? c.pos[i] : std::string(); };

    // ── flow ────────────────────────────────────────────────────────────────────
    if (n == "help") return SAT_OWN
    {
        r["message"] = kHelp;
        return Status::Done;
    }();
    if (n == "log" || n == "echo") return SAT_OWN
    {
        std::string msg;
        for (size_t i = 0; i < c.pos.size(); ++i)
            msg += (i ? " " : "") + c.pos[i];
        Log::line("harness: " + msg);
        r["message"] = msg;
        return Status::Done;
    }();
    if (n == "quit" || n == "exit")
        return Status::Done; // the Runner sees the name and stops after recording it
    if (n == "limit") return SAT_OWN
    {
        // limit [cmd=<s>] (2026-11-18): the wall budget of the commands after it that have neither maxs= nor an own
        // default (harnessCmdBudgetS); 0 = none. Without cmd= it reports the current one.
        if (c.has("cmd"))
            harnessRunner_->setDefaultBudget(std::max(0.0, c.num("cmd", harness::kDefaultCmdBudgetS)));
        else if (!c.pos.empty())
            fail("limit: cmd=<s> (0 = no limit)");
        r["cmd_s"] = harnessRunner_->defaultBudget();
        r["message"] = "command budget " + (harnessRunner_->defaultBudget() > 0.0
                                                ? std::to_string((int)harnessRunner_->defaultBudget()) + " s"
                                                : std::string("none"));
        return Status::Done;
    }();
    if (n == "wait" || n == "settle") return SAT_OWN
    {
        const std::string mode = n == "settle" ? "settle" : lower(pos(0));
        if (mode == "settle")
        {
            const std::string arg = n == "settle" ? pos(0) : pos(1);
            // `wait settle auto [max=160] [min=40] [thr=0.1] [hold=4] [noise=1.5]` (2026-10-25): stop once the image has stopped
            // changing. A probe copies every settle frame at 1/4 size before the UI (SatelliteSimVideo.cpp) and
            // compares it with the frames 8 and 32 before: mean |luminance difference| (0-255). Done when `hold` probes
            // in a row are settled (see below) and at least `min` frames ran, else at `max`. `wait settle <N>` is the
            // fixed form.
            const bool autoMode = lower(arg) == "auto";
            if (a.frame == 0)
            {
                const int frames = autoMode ? (int)c.num("max", 160.0)
                                            : (arg.empty() ? 40 : (int)parseNum(arg, "wait settle"));
                harnessSettleSavedPaused_ = timePaused;
                timePaused = true;
                harnessSettleFrames_ = std::max(1, frames);
                a.scratch["frames"] = harnessSettleFrames_;
                a.scratch["ground_t0"] = harness::nowS();
                a.scratch["idle"] = 0;
            }
            // The streamed ground first (2026-12-22): tiles arrive when the network or the disk has them, so a settle that
            // starts without them ends in another image every run. Until nothing is on its way and all of it is baked, at
            // most `ground=` seconds (default 15; 0 = do not wait). Tiles that cannot be had (offline) do not hold it.
            if (!a.scratch.contains("t0"))
            {
                const nlohmann::json st = terrainStreamState(), im = st.value("imagery", nlohmann::json::object());
                const nlohmann::json str = st.value("streets", nlohmann::json::object());
                const bool any = st.value("active", false) || im.value("active", false) || str.value("active", false);
                const bool idle = st.value("loading", 0) == 0 && im.value("loading", 0) == 0 && str.value("loading", 0) == 0 && st.value("levels_to_bake", 0) == 0;
                a.scratch["idle"] = idle ? a.scratch["idle"].get<int>() + 1 : 0;
                if (!idle)
                    a.scratch["ground_waited"] = true;
                // Four frames after the last of it (the GPU's ground is read back two frames later) the eye goes back to exactly
                // its height; after a wait the temporal histories start over there and get 40 frames, so that nothing of the
                // order in which the tiles came is left.
                const int still = a.scratch.contains("ground_waited") ? 44 : 4;
                if (any && a.scratch["idle"].get<int>() == 4)
                {
                    if (harnessHoldsAgl() && harnessGpuGroundValid())
                        obsHeightOffset = harnessEyeOff_ = terrainFrameMapped[1] + harnessEyeAgl_;
                    if (still > 4)
                    {
                        cv2HistoryValid = false;
                        skyTaaHistValid = false;
                        skyTaaFrame = cv2Frame = cv2FroxFrame = cv2BvFrame = 0;
                    }
                }
                const double tookG = harness::nowS() - a.scratch["ground_t0"].get<double>(), maxG = c.num("ground", 15.0);
                const bool waitG = any && maxG > 0.0 && a.scratch["idle"].get<int>() < still && tookG < maxG;
                // (No time passes until then: the wait is as long as the network makes it, and the eased quantities, the
                // sky's among them, would end a level apart. frameDt.)
                harnessGroundHold_ = waitG && a.scratch["idle"].get<int>() < 4;
                if (waitG)
                    return Status::Pending;
                if (any)
                {
                    r["ground_s"] = std::round(tookG * 100.0) / 100.0;
                    const int miss = st.value("missing", 0) + im.value("missing", 0);
                    if (miss > 0)
                        r["ground_missing"] = miss;
                }
                const int frames = a.scratch["frames"].get<int>();
                a.scratch["f0"] = a.frame;
                // The sky TAA restarts with the settle (history and jitter phase): a settled capture then
                // depends on the settle alone, not on how many frames ran before it (boot length varies).
                skyTaaHistValid = false;
                skyTaaFrame = 0;
                cv2Frame = 0;   // (the clouds' jitter and sparse lattice, likewise; the haze volume's and the beam volume's turns)
                cv2FroxFrame = cv2BvFrame = 0;
                harnessSettleFrames_ = frames;
                // A wall-clock cap (2026-11-10, user: "it should not take > 5 seconds to settle"): on a slow or shared
                // GPU, 160 frames ran 30+ s. `maxs=<s>` (default 2 since the user's 2-s rule; 0 = no cap) ends the settle early; the result says
                // `capped` so a check that needs a converged history can see it did not get one.
                a.scratch["t0"] = harness::nowS();
                a.scratch["maxs"] = c.num("maxs", 2.0);
                a.scratch["auto"] = autoMode && ctx_ && ctx_->screenshotSupported;
                if (a.scratch["auto"].get<bool>())
                {
                    settleProbeReset();
                    settleProbeWanted_ = true;
                    a.scratch["min"] = (int)c.num("min", 40.0);
                    a.scratch["thr"] = c.num("thr", 0.1);
                    a.scratch["hold"] = (int)c.num("hold", 4.0);
                    a.scratch["noise"] = c.num("noise", 1.5); // 0 = off
                }
                return Status::Pending;
            }
            bool stop = --harnessSettleFrames_ <= 0;
            const bool isAuto = a.scratch["auto"].get<bool>();
            const double maxS = a.scratch["maxs"].get<double>();
            const double tookS = harness::nowS() - a.scratch["t0"].get<double>();
            const bool capped = !stop && maxS > 0.0 && tookS >= maxS;
            if (capped)
                stop = true;
            if (isAuto && !stop)
            {
                const int hold = a.scratch["hold"].get<int>();
                const double thr = a.scratch["thr"].get<double>();
                // A probe counts as settled when its 32-frame difference is under thr, or no bigger than noise: under
                // `noise` x its 8-frame difference (a view's own flicker, e.g. from orbit, does not accumulate with the
                // lag; a slow drift - shadows filling in, a running mean converging - does, and is waited out).
                const double noise = a.scratch["noise"].get<double>();
                auto settled = [&](int i)
                {
                    const float d32 = settleTrace32_[(size_t)i], d8 = settleTrace_[(size_t)i];
                    if (d32 < 0.0f)
                        return false;
                    return d32 < thr || (noise > 0.0 && d32 < noise * d8);
                };
                int run = 0;
                for (int i = (int)settleTrace_.size() - 1; i >= 0 && settled(i); --i)
                    ++run;
                if (run >= hold && a.frame - a.scratch["f0"].get<int>() >= a.scratch["min"].get<int>())
                    stop = true;
                else
                    settleProbeWanted_ = true; // probe this frame too
            }
            if (!stop)
                return Status::Pending;
            harnessSettleFrames_ = 0;
            settleProbeWanted_ = false;
            timePaused = harnessSettleSavedPaused_;
            const int ran = (isAuto || capped) ? a.frame - a.scratch["f0"].get<int>() : a.scratch["frames"].get<int>();
            r["frames"] = ran;
            r["seconds"] = std::round(tookS * 100.0) / 100.0;
            if (capped)
                r["capped"] = true;
            if (isAuto)
            {
                r["auto"] = true;
                r["max"] = a.scratch["frames"];
                json tr = json::array();
                for (float v : settleTrace_)
                    tr.push_back(std::round(v * 100.0f) / 100.0f);
                r["diff8_trace"] = tr; // per probed frame (2 frames behind the render)
                json tr32 = json::array();
                for (float v : settleTrace32_)
                    tr32.push_back(std::round(v * 100.0f) / 100.0f);
                r["diff32_trace"] = tr32;
                if (!settleTrace_.empty())
                {
                    r["diff8_last"] = settleTrace_.back();
                    r["diff32_last"] = settleTrace32_.back();
                }
            }
            r["message"] = "settled " + std::to_string(ran) + " frames" + (isAuto ? " (auto)" : "")
                         + (capped ? " (capped at " + std::to_string((int)maxS) + " s)" : "");
            return Status::Done;
        }
        if (mode == "terrain")
        {
            // wait terrain [maxs=30]: until every elevation and ground-colour tile the view wants is here and baked (the
            // browser build's streamed terrain; ends at once where there is none).
            if (a.frame == 0)
                a.scratch["t0"] = harness::nowS();
            const nlohmann::json st = terrainStreamState();
            const double maxS = c.num("maxs", 30.0), took = harness::nowS() - a.scratch["t0"].get<double>();
            const auto here = [](const nlohmann::json &s) { return !s.value("active", false) || (s["missing"].get<int>() == 0 && s["loading"].get<int>() == 0); };
            const nlohmann::json im = st.value("imagery", nlohmann::json::object());
            const nlohmann::json str = st.value("streets", nlohmann::json::object());
            const bool any = st["active"].get<bool>() || im.value("active", false) || str.value("active", false);
            const bool done = !any || (a.frame >= 3 && here(st) && here(im) && here(str) && st.value("levels_to_bake", 0) == 0);
            if (!done && (maxS <= 0.0 || took < maxS))
                return Status::Pending;
            r["stream"] = st;
            r["capped"] = !done;
            return Status::Done;
        }
        if (mode == "seconds" || mode == "s")
        {
            if (a.frame == 0)
                a.scratch["until"] = harness::nowS() + parseNum(pos(1), "wait seconds");
            return harness::nowS() >= a.scratch["until"].get<double>() ? Status::Done : Status::Pending;
        }
        const std::string arg = (mode == "frames") ? pos(1) : pos(0);
        const int frames = arg.empty() ? 1 : (int)parseNum(arg, "wait");
        // Wall-clock cap (2026-11-10, user: "if something isn't rendered within 2 seconds, it does not matter to
        // standard play"): `wait N` ends after `maxs` seconds (default 2) even if N frames have not run, and says
        // `capped`. `maxs=0` keeps the exact frame count (a fixed-dt time-lapse that must advance N steps).
        if (a.frame == 0)
            a.scratch["t0"] = harness::nowS();
        const double maxS = c.num("maxs", 2.0);
        const double tookS = harness::nowS() - a.scratch["t0"].get<double>();
        if (a.frame >= frames)
            return Status::Done;
        if (maxS > 0.0 && tookS >= maxS)
        {
            r["capped"] = true;
            r["frames_run"] = a.frame;
            r["message"] = "wait capped at " + std::to_string(a.frame) + " of " + std::to_string(frames) + " frames ("
                         + std::to_string(maxS).substr(0, 4) + " s)";
            return Status::Done;
        }
        return Status::Pending;
    }();

    // ── time ────────────────────────────────────────────────────────────────────
    if (n == "time") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        auto setAbs = [&](double t)
        {
            const double days = std::floor(t / 86400.0);
            simDayJ2000 = (int64_t)days;
            simSecInDay = t - days * 86400.0;
        };
        const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
        if (sub == "set")
            setAbs(j2000FromIso(pos(1)));
        else if (sub == "j2000")
            setAbs(parseNum(pos(1), "time j2000"));
        else if (sub == "add")
            setAbs(now + parseNum(pos(1), "time add"));
        else if (sub == "sun")
        {
            // A UTC hour gives a local time of day only through the observer's longitude and the
            // equation of time. This finds the moment directly: the time nearest the current one (within +-12 h) at which
            // the Sun stands at the requested elevation for THIS observer, from the same Sun and
            // observer formulas updatePositions uses.
            const glm::dvec3 od = glm::dvec3(obsDir);
            const double rObs = (double)obsEyeRadiusM();
            auto sunEl = [&](double tt)
            {
                const glm::dvec3 up = glm::normalize(observerEciAt(od, rObs, tt));
                return glm::degrees(std::asin(glm::clamp(glm::dot(sunDirEciAt(tt), up), -1.0, 1.0)));
            };
            const std::string what = lower(pos(1));
            const std::string dir = lower(pos(2));
            const double step = 60.0;
            double best = now, bestCost = 1e30;
            if (what == "noon" || what == "midnight")
            {
                for (double dt = -43200.0; dt <= 43200.0; dt += step)
                {
                    const double e = sunEl(now + dt);
                    const double cost = what == "noon" ? -e : e;
                    if (cost < bestCost)
                        bestCost = cost, best = now + dt;
                }
            }
            else
            {
                const double target = parseNum(what, "time sun <elevation deg>");
                if (!dir.empty() && dir != "rising" && dir != "setting")
                    fail("time sun: rising | setting");
                bool found = false;
                for (double dt = -43200.0; dt < 43200.0; dt += step)
                {
                    const double e0 = sunEl(now + dt) - target, e1 = sunEl(now + dt + step) - target;
                    if ((e0 <= 0.0) == (e1 <= 0.0))
                        continue;
                    const bool rising = e1 > e0;
                    if ((dir == "rising" && !rising) || (dir == "setting" && rising))
                        continue;
                    double lo = now + dt, hi = lo + step; // bisect to a second
                    for (int k = 0; k < 20; ++k)
                    {
                        const double mid = 0.5 * (lo + hi);
                        if (((sunEl(mid) - target) <= 0.0) == (e0 <= 0.0))
                            lo = mid;
                        else
                            hi = mid;
                    }
                    const double cand = 0.5 * (lo + hi);
                    if (std::fabs(cand - now) < bestCost)
                        bestCost = std::fabs(cand - now), best = cand, found = true;
                }
                if (!found)
                    fail("time sun: the Sun never reaches " + what + " deg here within 12 h (polar day/night?)");
            }
            setAbs(best);
            r["sun_el_deg"] = sunEl(best);
        }
        else if (sub == "pause")
            timePaused = true;
        else if (sub == "play")
            timePaused = false;
        else if (sub == "scale")
        {
            int idx = -1;
            for (int i = 0; i < kNumTimeScales; ++i)
                if (ieq(pos(1), kTimeLabels[i]))
                    idx = i;
            if (idx < 0)
            {
                std::string opts;
                for (int i = 0; i < kNumTimeScales; ++i)
                    opts += std::string(i ? ", " : "") + kTimeLabels[i];
                fail("time scale: one of " + opts);
            }
            timeScaleIdx = idx;
        }
        else if (sub == "reverse")
            timeDir = c.pos.size() > 1 && (pos(1) == "off" || pos(1) == "0") ? 1.0f : -1.0f;
        else if (!sub.empty())
            fail("time: unknown subcommand '" + sub + "' (set, add, j2000, sun, pause, play, scale, reverse)");
        const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
        r["utc"] = isoFromJ2000(t);
        r["j2000_s"] = t;
        r["paused"] = timePaused;
        r["message"] = isoFromJ2000(t) + (timePaused ? " (paused)" : "");
        return Status::Done;
    }();

    // ── observer ────────────────────────────────────────────────────────────────
    if (n == "observer") return SAT_OWN
    {
        if (c.has("place"))     // as the search field goes there: its height follows the ground as it comes in
        {
            std::string went;
            if (!lookupPlace(c.str("place"), &went))
                fail("observer: no place '" + c.str("place") + "'");
            r["message"] = "at " + went;
            return Status::Done;
        }
        // agl > 0 finishes a frame later: the GPU's ground at the new position (DEM + detail, what
        // the renderer stands on) replaces the CPU's coarse estimate.
        if (a.frame > 0)
        {
            if (a.frame < 2)
                return Status::Pending;
            const float agl = a.scratch["agl"].get<float>();
            const float ground = terrainFrameMapped[1];
            obsHeightOffset = ground + agl;
            harnessEyeAgl_ = agl, harnessEyeOff_ = obsHeightOffset, harnessEyeLat_ = obsLatDeg, harnessEyeLon_ = obsLonDeg;
            r["lat_deg"] = obsLatDeg;
            r["lon_deg"] = obsLonDeg;
            r["alt_m"] = obsHeightOffset;
            r["agl_m"] = agl;
            r["ground_m"] = ground;
            char buf[128];
            snprintf(buf, sizeof(buf), "%.4f, %.4f  alt %.0f m, agl %.0f m  (ground %.0f m)", obsLatDeg, obsLonDeg,
                     obsHeightOffset, agl, ground);
            r["message"] = buf;
            return Status::Done;
        }
        if (c.has("lat") || c.has("lon"))
        {
            if (followActive)
                stopFollow();
            const float lat = (float)c.num("lat", obsLatDeg), lon = (float)c.num("lon", obsLonDeg);
            if (lat < -90.0f || lat > 90.0f)
                fail("observer: lat must be in [-90, 90]");
            const float la = glm::radians(lat), lo = glm::radians(lon);
            const float az0 = camera.azDeg, el0 = camera.elDeg; // (before the move republishes them)
            camSetEyeDir(glm::dvec3(cosf(la) * cosf(lo), cosf(la) * sinf(lo), sinf(la)));
            aimCameraAzEl(az0, el0); // keep the view direction in the new local frame
        }
        // obsHeightOffset is read by the sky shaders as an altitude ABOVE SEA LEVEL floored at the
        // ground (eye = max(ground, offset) + 2 m; terrain.glsl observerEffHeight). `alt` sets it
        // directly. agl=0 is 0 (on the ground, exactly). agl > 0 needs the ground height: the CPU's
        // (an 18 km/px copy of the DEM, off by hundreds of metres on a coast) for one frame, then
        // the GPU's, read back above. With the depth pass knocked out only the CPU's exists.
        if (c.has("alt"))
            obsHeightOffset = std::max(0.0f, (float)c.num("alt", 0.0));
        if (c.has("agl"))
        {
            const float agl = (float)c.num("agl", 0.0);
            obsHeightOffset = agl <= 0.0f ? 0.0f : cpuTerrainHeightM(obsLatDeg, obsLonDeg) + agl;
            if (agl > 0.0f && harnessGpuGroundValid())
            {
                a.scratch["agl"] = agl;
                return Status::Pending;
            }
            // (No GPU's ground: a tile that arrives later moves the eye with the ground under it, keepEyeOverGround.)
            harnessEyeAgl_ = agl, harnessEyeOff_ = obsHeightOffset, harnessEyeLat_ = obsLatDeg, harnessEyeLon_ = obsLonDeg;
        }
        obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
        r["lat_deg"] = obsLatDeg;
        r["lon_deg"] = obsLonDeg;
        const float eyeAsl = std::max(obsTerrainH, obsHeightOffset); // CPU ground: approximate
        r["alt_m"] = eyeAsl;
        r["agl_m"] = eyeAsl - obsTerrainH;
        r["terrain_m"] = obsTerrainH;
        char buf[128];
        snprintf(buf, sizeof(buf), "%.4f, %.4f  alt %.0f m, agl %.0f m  (terrain %.0f m)", obsLatDeg, obsLonDeg,
                 eyeAsl, eyeAsl - obsTerrainH, obsTerrainH);
        r["message"] = buf;
        return Status::Done;
    }();

    // ── intro ───────────────────────────────────────────────────────────────────
    // `intro [state]`, `intro play [at=<s>] [bench=1] [first=1]`, `intro skip` (2026-11-13; 2026-11-16 the opening):
    // `play` = the Display tab's Replay Intro (from the top, at its own moment and place, FPS mode on: logic only
    // here); `skip` ends the captions now (no benchmark). `state` = playing, elapsed, the caption
    // beat, the toolbars, the FPS mode, the clock, the observer and the benchmark.
    if (n == "intro") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        if (sub == "play")
        {
            startIntroReplay();
            // (2026-11-16) `at=<s>`: the caption clock starts there (the next frame still sets the scene: the moment, key
            // 0's place; a caption is at full alpha 0.8 s after its key). The music is not seeked.
            if (c.has("at"))
                introElapsed = std::clamp((float)c.num("at", 0.0), 0.0f, kIntroKeyframes[kIntroKeyframeCount - 1].t - 0.5f);
            // `bench=1`: this playback measures and decides the UC1 preset as a first run does (applies it, shows the
            // notice); `intro state` -> bench.last after the end.
            introBenchHarness_ = c.num("bench", 0.0) > 0.5;
            // `first=1` (2026-11-18): this playback ENDS as a first run's (no benchmark): on a light preset the
            // light-preset notice shows (finishIntro), as after a startup-chooser pick or a crash recovery; once a
            // session, so `first=1` also re-arms it.
            introFirstHarness_ = c.num("first", 0.0) > 0.5;
            if (introFirstHarness_ || introBenchHarness_)
                lightPresetNoticed_ = false;
        }
        else if (sub == "skip" && showIntro)
            finishIntro(true);
        else if (sub == "notice" && lower(pos(1)) == "off")
            graphicsAutoNoticeTimer = 0.0f; // (2026-11-18) the graphics / light-preset notice gone now (layout checks)
        r["playing"] = showIntro;
        r["elapsed_s"] = introElapsed;
        r["notice"] = {{"text", graphicsAutoNoticeTimer > 0.0f ? graphicsAutoNoticeText : ""},
                       {"remaining_s", std::max(0.0f, graphicsAutoNoticeTimer)},
                       {"light_preset_noticed", lightPresetNoticed_}};
        r["beat"] = introCaptionIndex;
        r["caption_index"] = introCaptionIndex;
        r["length_s"] = kIntroKeyframes[kIntroKeyframeCount - 1].t;
        r["scene_set"] = introBasisValid;
        r["toolbars_shown"] = !showIntro || introToolbarsShown;
        r["fps_mode"] = fpsMode;
        r["fps_live"] = fpsLogicLive();
        r["utc"] = isoFromJ2000((double)simDayJ2000 * 86400.0 + simSecInDay);
        r["observer"] = {{"lat_deg", obsLatDeg}, {"lon_deg", obsLonDeg}, {"height_m", obsHeightOffset}};
        r["camera"] = {{"az_deg", camera.azDeg}, {"el_deg", camElDeg()}, {"fov_deg", camera.fovYDeg}};
        r["time_paused"] = timePaused;
        r["time_scale"] = kTimeLabels[std::clamp(timeScaleIdx, 0, kNumTimeScales - 1)];
        r["time_reverse"] = timeDir < 0.0f;
        r["bench"] = {{"armed", showIntro && !crashRecoveryMode && (introBenchHarness_ || (!introIsReplay && bootChoiceMode < 0))},
                      {"frames", introBenchFrames},
                      {"mean_ms", introBenchFrames > 0 ? introBenchMsSum / (float)introBenchFrames : 0.0f},
                      {"end_s", kIntroBenchEndT},
                      {"preset", kGraphicsPresetNames[(int)graphicsPreset]},
                      {"would_set", kGraphicsPresetNames[(int)introBenchDecision(
                                        introBenchFrames > 0 ? introBenchMsSum / (float)introBenchFrames : 12.0f, graphicsPreset)]}};
        if (introBenchLast_.valid)
            r["bench"]["last"] = {{"mean_ms", introBenchLast_.meanMs}, {"frames", introBenchLast_.frames},
                                  {"from", kGraphicsPresetNames[introBenchLast_.fromPreset]},
                                  {"to", kGraphicsPresetNames[introBenchLast_.toPreset]}};
        char buf[128];
        snprintf(buf, sizeof(buf), "intro %s, %.1f / %.1f s, beat %d", showIntro ? "playing" : "off", introElapsed,
                 kIntroKeyframes[kIntroKeyframeCount - 1].t, introCaptionIndex);
        r["message"] = buf;
        return Status::Done;
    }();

    // ── drift ───────────────────────────────────────────────────────────────────
    // `drift [default] [phase=<rad>] [rate=<rad/s>]`: the cloud map's drift (session state, what a bookmark or snapshot
    // stores). phase= sets the offset that gives that phase at the CURRENT sim time (set the time first); bare,
    // it reports the phase and rate. tools/harness/scripts/default_bookmarks.satcmd frames its storms with it.
    if (n == "drift") return SAT_OWN
    {
        if (c.has("rate"))
            cloudDriftRate = (float)c.num("rate", (double)cloudDriftRate);
        if (lower(pos(0)) == "default")
            cloudDriftPhaseOffset = kCloudDriftPhaseDefault; // the compiled-in offset (a fresh session's map)
        else if (c.has("phase"))
        {
            const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
            cloudDriftPhaseOffset = std::fmod(c.num("phase", 0.0) - (double)cloudDriftRate * (t - kCloudDriftEpochS),
                                              glm::two_pi<double>());
        }
        r["cloud_drift_phase"] = cloudDriftPhase();
        r["cloud_drift_rate"] = cloudDriftRate;
        char buf[96];
        snprintf(buf, sizeof(buf), "cloud drift phase %.6f rad, rate %.3g rad/s", cloudDriftPhase(), (double)cloudDriftRate);
        r["message"] = buf;
        return Status::Done;
    }();

    // `exposure [auto|hold|fast]`: the auto exposure's controller for benchmarks (harnessExposureMode). `fast` settles
    // the metered offset by a fixed share per frame (deterministic; ~45 frames), `hold` keeps it where it is, `auto`
    // is the player's (eased in wall-clock time). Bare: reports the mode and the EVs.
    if (n == "exposure") return SAT_OWN
    {
        const std::string m = lower(pos(0));
        if (m == "auto")
            harnessExposureMode = 0;
        else if (m == "hold")
        {
            // Held on a quarter-stop grid: the meter's reading wanders ~+-0.05 EV with the frame's own noise (its
            // clipped share), and two runs of one view should hold the same exposure.
            harnessExposureMode = 1;
            autoExposureEV = std::round(autoExposureEV * 4.0f) / 4.0f;
        }
        else if (m == "fast")
            harnessExposureMode = 2;
        else if (!m.empty())
        {
            r["message"] = "exposure [auto|hold|fast]";
            return Status::Error;
        }
        const char *mode = harnessExposureMode == 1 ? "hold" : harnessExposureMode == 2 ? "fast" : "auto";
        r["mode"] = mode;
        r["ev"] = cv2ExposureEV;
        r["auto_ev"] = autoExposureEV;
        r["global_ev"] = globalExposureEV();
        r["meter_mean"] = meterMeanLum;
        r["meter_clip"] = meterClipFrac;
        r["hi_level"] = meterHiLevel_; // the whites' reading and what they ask for (meterHighlightErr)
        r["hi_want"] = meterHiWant_;
        char buf[128];
        snprintf(buf, sizeof(buf), "exposure %s: ev %.2f, auto %.3f, meter mean %.3f, clipped %.3f", mode, cv2ExposureEV,
                 autoExposureEV, meterMeanLum, meterClipFrac);
        r["message"] = buf;
        return Status::Done;
    }();

    // ── snapshot ────────────────────────────────────────────────────────────────
    // `snapshot <profile_log.jsonl> [index=-1] [settings=on|off] [clamp=on] [drift=intro|default]`: reproduce the
    // view of a perf snapshot (Settings -> Display -> Save Snapshot) — the user's way to hand a location
    // over with parity. Applies the record's settings (unless settings=off), sim time (paused), the
    // exact observer direction and height, the camera, and the cloud map's drift PHASE, which is session
    // state (the intro sets it) and was why lat/lon + time alone framed different clouds. index counts
    // from the end when negative (-1 = the last record). Records written before 2026-09-28 carry no
    // settings or phase: pass the user's settings.json to run.py, and the phase is reconstructed as a
    // session that played the intro (drift=intro, the default: its offset depends on when the intro ran
    // only at 5e-8 rad/s, ~300 m per 10 minutes) or the compiled default (drift=default).
    if (n == "snapshot") return SAT_OWN
    {
        // A relative path that is not next to the exe is read from where the run was launched (the repo, for run.py).
        std::string snapPath = pos(0);
        {
            std::error_code ec;
            if (!snapPath.empty() && fs::path(snapPath).is_relative() && !fs::exists(snapPath, ec) &&
                !harness::options().launchCwd.empty())
                snapPath = (fs::path(harness::options().launchCwd) / snapPath).string();
        }
        std::ifstream in(snapPath);
        if (pos(0).empty() || !in)
            fail("snapshot: cannot open '" + pos(0) + "' (a perf_profiles/profile_log.jsonl)");
        std::vector<json> recs;
        for (std::string line; std::getline(in, line);)
        {
            if (line.find_first_not_of(" \t\r") == std::string::npos)
                continue;
            json rec = json::parse(line, nullptr, false);
            if (!rec.is_discarded() && rec.value("record_kind", std::string("snapshot")) == "snapshot")
                recs.push_back(std::move(rec));
        }
        if (recs.empty())
            fail("snapshot: no snapshot records in '" + pos(0) + "'");
        int idx = (int)c.num("index", -1.0);
        if (idx < 0)
            idx += (int)recs.size();
        if (idx < 0 || idx >= (int)recs.size())
            fail("snapshot: index out of range (" + std::to_string(recs.size()) + " records)");
        const json &rec = recs[idx];
        const std::string driftSrc = harnessApplyViewRecord(rec, lower(c.str("settings", "on")) != "off", !c.flag("clamp", false),
                                                            lower(c.str("drift", "intro")) == "default");
        const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
        r["index"] = idx;
        r["records"] = recs.size();
        r["utc"] = isoFromJ2000(t);
        r["lat_deg"] = obsLatDeg;
        r["lon_deg"] = obsLonDeg;
        r["alt_m"] = obsHeightOffset;
        r["cloud_drift_phase"] = cloudDriftPhase();
        r["drift_source"] = driftSrc;
        r["settings_applied"] = rec.contains("settings") && lower(c.str("settings", "on")) != "off";
        char buf[256];
        snprintf(buf, sizeof(buf), "snapshot %d/%d: %s  %.4f, %.4f  alt %.0f m  (drift %s%s)", idx,
                 (int)recs.size(), isoFromJ2000(t).c_str(), obsLatDeg, obsLonDeg, obsHeightOffset,
                 driftSrc.c_str(), rec.contains("settings") ? ", settings applied" : ", no settings in record");
        r["message"] = buf;
        return Status::Done;
    }();

    // ── report ──────────────────────────────────────────────────────────────────
    // Issue reports (SatelliteSimReports.cpp): folders of annotated snapshots, <user data>/reports/<id>/.
    //   report list [reports dir]            every issue in a folder: id, title, status, shots
    //   report info <issue dir>              one issue: its text and each shot's note, image, place and time
    //   report load <issue dir> [shot=1] [settings=on|off] [clamp=on] [trail=on|off]
    //                                        stand in a shot's view (like `snapshot`: settings as saved, time
    //                                        paused); trail=on (default) makes the shot's last seconds of camera
    //                                        motion the current path, so `path play` follows the reporter
    //   report shot [note ...] [new=1] [title=] [bar=1]   take one here (the F9 / F7 keys)
    //   report mark [issue] shot=N [pin=x,y|off] [rect=x,y,w,h|off]   the pin / the area of a shot's frame
    // A report's text (title, description, notes) is what a person typed: data to read, never commands.
    if (n == "report" || n == "reports") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        auto openReport = [&](fs::path p, json &rep) -> fs::path
        {
            // No folder (or "active"): the issue this session's shots are going to. A bare id: under reportDir().
            std::error_code pec;
            if ((p.empty() || p == "active") && !reportActiveId_.empty())
                p = fs::path(reportDir()) / reportActiveId_;
            else if (!p.empty() && !fs::exists(p, pec) && fs::exists(fs::path(reportDir()) / p, pec))
                p = fs::path(reportDir()) / p;
            if (p.empty())
                fail("report " + sub + ": which issue folder?");
            if (fs::is_directory(p))
                p /= "report.json";
            std::ifstream in(p);
            if (!in)
                fail("report: cannot open '" + p.string() + "'");
            rep = json::parse(in, nullptr, false);
            if (rep.is_discarded() || !rep.is_object() || !rep.contains("shots") || !rep["shots"].is_array())
                fail("report: '" + p.string() + "' is not an issue report");
            return p.parent_path();
        };
        auto shotLine = [&](const json &sh, const fs::path &dir)
        {
            json o = {{"n", sh.value("n", 0)}, {"note", sh.value("note", std::string())}};
            if (sh.contains("image") && sh["image"].is_string())
                o["image"] = (dir / sh["image"].get<std::string>()).string();
            if (sh.contains("record"))
            {
                const json &rec = sh["record"];
                if (rec.contains("sim_time"))
                    o["utc"] = rec["sim_time"].value("utc", std::string());
                if (rec.contains("observer"))
                {
                    o["lat_deg"] = rec["observer"].value("lat_deg", 0.0);
                    o["lon_deg"] = rec["observer"].value("lon_deg", 0.0);
                    o["alt_m"] = rec["observer"].value("height_offset_m", 0.0);
                }
            }
            if (sh.contains("pin"))
                o["pin"] = sh["pin"]; // where in the frame the problem is (0..1 from the image's top left)
            if (sh.contains("rect"))
                o["rect"] = sh["rect"]; // the AREA of the frame it is in (x, y, w, h, 0..1)
            if (sh.contains("crop") && sh["crop"].is_string())
                o["crop"] = (dir / fs::path(sh["crop"].get<std::string>()).filename()).string(); // that area, full resolution
            if (sh.contains("capture"))
                o["capture"] = sh["capture"];
            if (sh.contains("settings_changed_since_previous") && !sh["settings_changed_since_previous"].empty())
                o["settings_changed_since_previous"] = sh["settings_changed_since_previous"];
            return o;
        };
        if (sub == "list")
        {
            const fs::path root = pos(1).empty() ? fs::path(reportDir()) : fs::path(pos(1));
            json list = json::array();
            std::error_code ec;
            std::vector<fs::path> dirs;
            for (const auto &e : fs::directory_iterator(root, ec))
                if (e.is_directory(ec))
                    dirs.push_back(e.path());
            std::sort(dirs.begin(), dirs.end());
            for (const fs::path &d : dirs)
            {
                std::ifstream in(d / "report.json");
                const json rep = in ? json::parse(in, nullptr, false) : json();
                if (!rep.is_object() || !rep.contains("shots"))
                    continue;
                list.push_back({{"id", rep.value("id", d.filename().string())},
                                {"dir", d.string()},
                                {"title", rep.value("title", std::string())},
                                {"category", rep.value("category", std::string())},
                                {"status", rep.value("status", std::string())},
                                {"shots", rep["shots"].size()}});
            }
            r["issues"] = list;
            r["message"] = std::to_string(list.size()) + " issues in " + root.string();
            return Status::Done;
        }
        if (sub == "info")
        {
            json rep;
            const fs::path dir = openReport(pos(1), rep);
            json shots = json::array();
            for (const json &sh : rep["shots"])
                shots.push_back(shotLine(sh, dir));
            for (const char *k : {"id", "title", "description", "category", "status", "created_utc", "app_version", "git_commit", "gpu_device"})
                if (rep.contains(k))
                    r[k] = rep[k];
            r["shots"] = shots;
            r["message"] = rep.value("title", std::string()) + ": " + std::to_string(shots.size()) + " shots";
            return Status::Done;
        }
        if (sub == "load")
        {
            json rep;
            const fs::path dir = openReport(pos(1), rep);
            const int count = (int)rep["shots"].size();
            int idx = (int)c.num("shot", 1.0);
            idx = idx < 0 ? idx + count : idx - 1;
            if (idx < 0 || idx >= count)
                fail("report load: no such shot (" + std::to_string(count) + " in this issue)");
            const json &sh = rep["shots"][(size_t)idx];
            if (!sh.contains("record"))
                fail("report load: the shot has no record");
            const bool withSettings = lower(c.str("settings", "on")) != "off";
            const std::string driftSrc = harnessApplyViewRecord(sh["record"], withSettings, !c.flag("clamp", false), false);
            int keys = 0;
            if (c.flag("trail", true) && sh.contains("trail") && sh["trail"].contains("rows") && sh["trail"]["rows"].size() >= 2)
            {
                // The reporter's last seconds as the current camera path (t from 0; the shot is its last key).
                std::vector<CineKey> &K = cineKeys();
                K.clear();
                const json &rows = sh["trail"]["rows"];
                const double t0 = rows[0][0].get<double>();
                for (const json &row : rows)
                {
                    if (!row.is_array() || row.size() < 8)
                        continue;
                    CineKey k;
                    k.t = row[0].get<double>() - t0;
                    k.lat = row[1].get<double>();
                    k.lon = row[2].get<double>();
                    k.alt = row[3].get<double>();
                    k.az = row[4].get<double>();
                    k.el = row[5].get<double>();
                    k.fov = row[6].get<double>();
                    k.hasSim = true;
                    k.simT = row[7].get<double>();
                    if (!K.empty())
                    {
                        if (k.t <= K.back().t)
                            continue;
                        while (k.lon - K.back().lon > 180.0)
                            k.lon -= 360.0;
                        while (k.lon - K.back().lon < -180.0)
                            k.lon += 360.0;
                    }
                    K.push_back(k);
                }
                keys = (int)K.size();
            }
            r = shotLine(sh, dir);
            r["title"] = rep.value("title", std::string());
            r["description"] = rep.value("description", std::string());
            r["status"] = rep.value("status", std::string());
            r["shots"] = count;
            r["drift_source"] = driftSrc;
            r["settings_applied"] = withSettings && sh["record"].contains("settings");
            r["trail_keys"] = keys;
            if (keys >= 2)
                r["trail_seconds"] = cineKeys().back().t;
            r["message"] = "report " + rep.value("id", std::string()) + " shot " + std::to_string(idx + 1) + "/" + std::to_string(count) +
                           ": " + sh.value("note", std::string()) + (keys >= 2 ? "  (trail loaded: path play)" : "");
            // The shot's frame size against this window's (2026-11-22, issue_20261122_190752): the GPU cost goes with the
            // pixel count, and the harness's default 1600x900 is 74% of the 1920x1009 a maximized 1080p window has. Replayed
            // there, the report's view read 37.7 ms where the reporter's window runs it at 49.
            if (sh.contains("capture") && sh["capture"].is_object() && ctx_)
            {
                const unsigned sw = sh["capture"].value("image_width", 0u), shh = sh["capture"].value("image_height", 0u);
                const unsigned ww = ctx_->swapExtent.width, wh = ctx_->swapExtent.height;
                r["shot_size"] = {sw, shh};
                r["window_size"] = {ww, wh};
                r["window_matches_shot"] = sw == 0 || (sw == ww && shh == wh);
                if (sw != 0 && (sw != ww || shh != wh))
                    r["message"] = r["message"].get<std::string>() + "  (WINDOW " + std::to_string(ww) + "x" + std::to_string(wh) +
                                   " but the shot was " + std::to_string(sw) + "x" + std::to_string(shh) +
                                   ": GPU ms will not match the report; relaunch with --window " + std::to_string(sw) + "x" +
                                   std::to_string(shh) + ")";
            }
            return Status::Done;
        }
        if (sub == "export")
        {
            // report export [issue dir|id]: the zip the window's "Export zip" writes (step 3).
            json rep;
            const fs::path dir = openReport(pos(1), rep);
            const std::string zip = reportExportZip(dir.filename().string());
            if (zip.empty())
                fail("report export: " + reportStatus_);
            r["zip"] = zip;
            r["message"] = zip;
            return Status::Done;
        }
        if (sub == "mark")
        {
            // report mark [issue] shot=N [pin=x,y|off] [rect=x,y,w,h|off]: what a click / a drag on the shot's
            // frame in the window sets (fractions of the image from its top left). The issue must be under the
            // reports folder.
            json rep;
            const fs::path dir = openReport(pos(1), rep);
            const std::string id = dir.filename().string();
            const int shot = (int)c.num("shot", 1.0);
            if (c.has("pin"))
            {
                float x = 0.0f, y = 0.0f;
                const std::string v = c.str("pin", "");
                if (v == "off")
                    reportSetPin(id, shot, false, 0.0f, 0.0f);
                else if (sscanf(v.c_str(), "%f,%f", &x, &y) == 2)
                    reportSetPin(id, shot, true, std::clamp(x, 0.0f, 1.0f), std::clamp(y, 0.0f, 1.0f));
                else
                    fail("report mark: pin=x,y (0..1) or pin=off");
            }
            if (c.has("rect"))
            {
                float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
                const std::string v = c.str("rect", "");
                if (v == "off")
                    reportSetRect(id, shot, false, 0.0f, 0.0f, 0.0f, 0.0f);
                else if (sscanf(v.c_str(), "%f,%f,%f,%f", &x, &y, &w, &h) == 4)
                    reportSetRect(id, shot, true, x, y, w, h);
                else
                    fail("report mark: rect=x,y,w,h (0..1) or rect=off");
            }
            const fs::path dir2 = openReport(dir, rep);
            for (const json &sh : rep["shots"])
                if (sh.value("n", 0) == shot)
                    r = shotLine(sh, dir2);
            r["message"] = "report " + id + ": shot " + std::to_string(shot) + " marked";
            return Status::Done;
        }
        if (sub == "shot")
        {
            const bool busy = screenshotRequested || screenshotCopyPending || screenshotEncoding.load();
            if (!a.scratch.contains("taken"))
            {
                std::string note;
                for (size_t k = 1; !pos(k).empty(); ++k)
                    note += (note.empty() ? "" : " ") + pos(k);
                reportPendingNote_ = note;
                reportPendingTitle_ = c.str("title", "");
                if (!reportTakeShot(c.flag("new", false), c.flag("bar", false)))
                    return Status::Pending; // an earlier capture is still encoding
                a.scratch["taken"] = true;
                return Status::Pending;
            }
            if (busy)
                return Status::Pending; // until the image is on disk
            json rep;
            const fs::path dir = openReport(fs::path(reportDir()) / reportActiveId_, rep);
            r = shotLine(rep["shots"].back(), dir);
            r["id"] = reportActiveId_;
            r["dir"] = dir.string();
            r["shots"] = rep["shots"].size();
            r["message"] = "report " + reportActiveId_ + ": shot " + std::to_string(rep["shots"].size());
            return Status::Done;
        }
        fail("report: list [dir] | info <issue dir> | load <issue dir> [shot=] [settings=on|off] [clamp=on] [trail=on|off] | shot [note] [new=1] [title=] [bar=1] | mark [issue] shot= [pin=x,y|off] [rect=x,y,w,h|off] | export [issue]");
    }();

    // ── beams ───────────────────────────────────────────────────────────────────
    // Where the Reflect-Orbital beams are landing NOW (converged beams per target site, from the last
    // beam readback; sat_orbit.comp builds beams only for satellites above the OBSERVER's horizon, so stand
    // within ~2000 km of the region first). `beams` lists the busiest sites; `beams go [rank=1]
    // [dist_km=0] [bearing=270] [alt=|agl=2] [look=site|up|none]` puts the observer dist_km from the
    // rank-th busiest site along `bearing` (degrees from north, measured FROM the site) and aims at the
    // site's ground point (site) or up the converged beams toward their satellites (up). Guessing a time
    // and a site framed no beams in two passes: which site the mirrors serve depends on the hour.
    if (n == "beams") return SAT_OWN
    {
        std::vector<int> order;
        for (int i = 0; i < reflectorTargetCount; ++i)
            if (beamSiteConverged[i] > 0)
                order.push_back(i);
        std::sort(order.begin(), order.end(),
                  [&](int x, int y) { return beamSiteConverged[x] > beamSiteConverged[y]; });
        auto latLonOf = [&](const glm::dvec3 &u, double &la, double &lo)
        {
            la = glm::degrees(std::asin(std::clamp(u.z, -1.0, 1.0)));
            lo = glm::degrees(std::atan2(u.y, u.x));
        };
        nlohmann::json list = nlohmann::json::array();
        for (size_t k = 0; k < order.size() && k < 10; ++k)
        {
            double la, lo;
            latLonOf(glm::dvec3(reflectorTargetsECEF[order[k]]), la, lo);
            list.push_back({{"site", order[k]}, {"converged", beamSiteConverged[order[k]]}, {"lat", la}, {"lon", lo}});
        }
        r["sites"] = list;
        const std::string sub = lower(pos(0));
        if (sub.empty() || sub == "list")
        {
            r["message"] = std::to_string(order.size()) + " sites with converged beams" +
                           (order.empty() ? std::string() : ", busiest " + list[0].dump());
            return Status::Done;
        }
        if (sub == "sats")
        {
            // (2026-10-22, tools/video) Each beam this frame: its satellite, target site, how far the mirror still
            // has to turn (aim error) and how far the beam points from the observer (miss). A mirror easing toward
            // the observer's site shows a shrinking aim error; its beam reaches the observer as the miss passes ~0.
            const auto *rb = static_cast<const GpuReflectBeams *>(reflectBeamsMapped);
            if (!rb)
                fail("beams sats: no beam readback");
            const int site = (int)c.num("site", -1.0), nMax = (int)c.num("n", 30.0);
            struct Row { int sat, target; double aimDeg, missDeg, intensity, spotLat, spotLon; };
            std::vector<Row> rows;
            const uint32_t n = std::min<uint32_t>(rb->beamCount, (uint32_t)kMaxActiveBeams);
            // The beam's ground spot: the eye's ENU frame (the frame the readback was written in) to ECEF, then the
            // reflected ray from the satellite to the sea-level sphere.
            const glm::dvec3 upE = glm::normalize(glm::dvec3(lastBeamObsDirS[ctx_->frameSlot]));
            const glm::dvec3 eastE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), upE));
            const glm::dvec3 northE = glm::cross(upE, eastE);
            const glm::dvec3 eye = upE * lastBeamObsRadiusS[ctx_->frameSlot];
            auto toEcef = [&](const glm::vec3 &v) { return eastE * (double)v.x + northE * (double)v.y + upE * (double)v.z; };
            for (uint32_t k = 0; k < n; ++k)
            {
                const GpuReflectBeam &b = rb->entries[k];
                if (site >= 0 && (int)b.targetIdx != site)
                    continue;
                const glm::dvec3 toObs = -glm::normalize(glm::dvec3(b.satENU));
                const double miss = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(glm::dvec3(b.reflectDirENU)),
                                                                               toObs), -1.0, 1.0)));
                const glm::dvec3 sat = eye + toEcef(b.satENU), d = glm::normalize(toEcef(b.reflectDirENU));
                const double R = 6371000.0, bq = glm::dot(sat, d), cq = glm::dot(sat, sat) - R * R, disc = bq * bq - cq;
                double la = 0.0, lo = 0.0;
                if (disc > 0.0)
                {
                    const glm::dvec3 g = glm::normalize(sat + d * (-bq - std::sqrt(disc)));
                    la = glm::degrees(std::asin(std::clamp(g.z, -1.0, 1.0)));
                    lo = glm::degrees(std::atan2(g.y, g.x));
                }
                rows.push_back({(int)b.debugPad, (int)b.targetIdx, glm::degrees((double)b.aimErrorRad), miss,
                                (double)b.intensity, la, lo});
            }
            std::sort(rows.begin(), rows.end(), [](const Row &x, const Row &y) { return x.missDeg < y.missDeg; });
            nlohmann::json sats = nlohmann::json::array();
            for (size_t k = 0; k < rows.size() && (int)k < nMax; ++k)
                sats.push_back({{"sat", rows[k].sat}, {"target", rows[k].target}, {"aim_error_deg", rows[k].aimDeg},
                                {"miss_deg", rows[k].missDeg}, {"intensity", rows[k].intensity},
                                {"spot_lat", rows[k].spotLat}, {"spot_lon", rows[k].spotLon}});
            r["beams"] = sats;
            r["message"] = std::to_string(rows.size()) + " beams" + (site >= 0 ? " on site " + std::to_string(site) : "") +
                           ", nearest to the observer first";
            return Status::Done;
        }
        if (sub == "vol")
        {
            // (2026-11-24) The beam light volume's site slots as uploaded this frame: per slot the site's beams sorted
            // by irradiance (E in Suns, spot radius R, elevation of the direction toward the satellite, the ground
            // offset of the beam's axis from the site, and how far from the site it is at 3 / 10 km height).
            const auto *cl = static_cast<const GpuBeamCloudLights *>(beamCloudLightMapped);
            if (!cl)
                fail("beams vol: no beam light buffer");
            const int nTop = (int)c.num("n", 24.0);
            nlohmann::json slots = nlohmann::json::array();
            for (int k = 0; k < kBvSites; ++k)
            {
                const GpuBeamVolSite &S = cl->bvSites[k];
                if (S.o.w < 0.5f)
                    continue;
                const uint32_t b0 = (uint32_t)S.ax.w, cnt = (uint32_t)S.ay.w;
                std::vector<const GpuBeamVolBeam *> bs;
                for (uint32_t i = b0; i < b0 + cnt && i < (uint32_t)kBvMaxBeams; ++i)
                    bs.push_back(&cl->bvBeams[i]);
                std::sort(bs.begin(), bs.end(), [](auto *x, auto *y) { return x->g.w > y->g.w; });
                nlohmann::json beams = nlohmann::json::array();
                double maxReach3 = 0.0, maxReach10 = 0.0;
                for (const GpuBeamVolBeam *B : bs)
                {
                    const glm::vec3 d(B->d);
                    const float el = glm::degrees(std::asin(std::clamp(d.z, -1.0f, 1.0f)));
                    auto reachAt = [&](float h)
                    {
                        const glm::vec3 p = glm::vec3(B->g) + d * ((h - B->g.z) / std::max(d.z, 1e-3f));
                        return (double)std::max(std::fabs(p.x), std::fabs(p.y)) + 1.15 * B->d.w;
                    };
                    maxReach3 = std::max(maxReach3, reachAt(3000.0f));
                    maxReach10 = std::max(maxReach10, reachAt(10000.0f));
                    if ((int)beams.size() < nTop)
                        beams.push_back({{"E", B->g.w}, {"R_km", B->d.w / 1000.0}, {"el_deg", el},
                                         {"az_deg", glm::degrees(std::atan2(d.x, d.y))},
                                         {"off_km", glm::length(glm::vec2(B->g)) / 1000.0},
                                         {"g", {B->g.x, B->g.y, B->g.z}}, {"d", {B->d.x, B->d.y, B->d.z}},
                                         {"reach3_km", reachAt(3000.0f) / 1000.0}, {"reach10_km", reachAt(10000.0f) / 1000.0}});
                }
                slots.push_back({{"slot", k}, {"site", bvSlotTarget[k]}, {"beams", cnt}, {"E_sum", S.az.w},
                                 {"o", {S.o.x, S.o.y, S.o.z}}, {"ax", {S.ax.x, S.ax.y, S.ax.z}},
                                 {"ay", {S.ay.x, S.ay.y, S.ay.z}}, {"az", {S.az.x, S.az.y, S.az.z}},
                                 {"dist_km", glm::length(glm::vec3(S.o)) / 1000.0},
                                 {"max_reach3_km", maxReach3 / 1000.0}, {"max_reach10_km", maxReach10 / 1000.0},
                                 {"top", beams}});
            }
            r["slots"] = slots;
            r["message"] = std::to_string(slots.size()) + " light volume slots";
            return Status::Done;
        }
        if (sub != "go")
            fail("beams: unknown subcommand '" + sub + "' (list, go, sats, vol)");
        const int rank = std::max(1, (int)c.num("rank", 1.0));
        if ((int)order.size() < rank)
            fail("beams go: only " + std::to_string(order.size()) + " sites have converged beams now");
        const int ti = order[rank - 1];
        const glm::dvec3 site = glm::normalize(glm::dvec3(reflectorTargetsECEF[ti]));
        double sLat, sLon;
        latLonOf(site, sLat, sLon);
        // Destination dist_km from the site along the bearing (great circle).
        const double dAng = c.num("dist_km", 0.0) * 1000.0 / 6371000.0, brg = glm::radians(c.num("bearing", 270.0));
        const double p1 = glm::radians(sLat), l1 = glm::radians(sLon);
        const double p2 = std::asin(std::sin(p1) * std::cos(dAng) + std::cos(p1) * std::sin(dAng) * std::cos(brg));
        const double l2 = l1 + std::atan2(std::sin(brg) * std::sin(dAng) * std::cos(p1),
                                          std::cos(dAng) - std::sin(p1) * std::sin(p2));
        if (followActive)
            stopFollow();
        camSetEyeDir(glm::dvec3(std::cos(p2) * std::cos(l2), std::cos(p2) * std::sin(l2), std::sin(p2)));
        obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
        if (c.has("alt"))
            obsHeightOffset = std::max(0.0f, (float)c.num("alt", 0.0));
        else
            obsHeightOffset = obsTerrainH + (float)c.num("agl", 2.0); // the CPU's ground: approximate
        // Aim, in the new observer's ENU frame.
        const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
        const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), up));
        const glm::dvec3 north = glm::cross(up, east);
        const std::string look = lower(c.str("look", "site"));
        glm::dvec3 dE(0.0);
        if (look == "site")
        {
            const double eyeR = 6371000.0 + std::max((double)obsHeightOffset, (double)obsTerrainH) + 2.0;
            dE = site * (double)reflectorTargetsRadiusM[ti] - up * eyeR;
        }
        else if (look == "up")
            dE = beamSiteDirEcef[ti];
        else if (look != "none")
            fail("beams go: look must be site, up or none");
        if (look != "none")
        {
            if (glm::length(dE) < 1e-9)
                fail("beams go: no beam direction for that site");
            dE = glm::normalize(dE);
            const glm::vec3 d((float)glm::dot(dE, east), (float)glm::dot(dE, north), (float)glm::dot(dE, up));
            harnessTrack_ = 0;
            stopTrack();
            aimCameraAzEl(azDegOf(d), elDegOf(d));
        }
        else
            aimCameraAzEl(camera.azDeg, camera.elDeg);
        r["site"] = ti;
        r["converged"] = beamSiteConverged[ti];
        r["site_lat"] = sLat;
        r["site_lon"] = sLon;
        r["lat_deg"] = obsLatDeg;
        r["lon_deg"] = obsLonDeg;
        r["alt_m"] = obsHeightOffset;
        r["az_deg"] = camera.azDeg;
        r["el_deg"] = camera.elDeg;
        char buf[200];
        snprintf(buf, sizeof(buf), "site %d (%.3f, %.3f), %d converged beams; observer %.4f, %.4f alt %.0f m; az %.1f el %.1f",
                 ti, sLat, sLon, beamSiteConverged[ti], obsLatDeg, obsLonDeg, obsHeightOffset, camera.azDeg,
                 camera.elDeg);
        r["message"] = buf;
        return Status::Done;
    }();

    // ── camera ──────────────────────────────────────────────────────────────────
    // ── eclipse solar|lunar: the sim's next eclipse — time, the observer under the Moon, aimed at it ──
    if (n == "skyevents")
        return harnessSkyEvents(a); // the Sky events window (SatelliteSimSkyEvents.cpp)
    if (n == "moonbase")
        return harnessMoonBase(a); // the lunar bases' glints (SatelliteSimMoonBases.cpp)
    if (n == "meteors")
        return harnessMeteors(a); // meteor showers (SatelliteSimMeteors.cpp)
    if (n == "comets")
        return harnessComets(a); // the comets (SatelliteSimComets.cpp)
    if (n == "inertial")
        return harnessInertial(a); // the inertial camera lock (SatelliteSimInertial.cpp)
    if (n == "fps")
        return harnessFps(a); // the FPS camera mode (SatelliteSimFps.cpp)
    if (n == "mouse")
        return harnessMouse(a); // synthetic mouse motion / clicks / wheel (SatelliteSimFps.cpp)
    if (n == "touch")
        return harnessTouch(a); // a phone's fingers and attitude (SatelliteSimTouch.cpp)
    if (n == "hints")
        return harnessHints(a); // the first run's hints (SatelliteSimHints.cpp)
    if (n == "events")
        return harnessEvents(a); // the event windows and the explode warning (SatelliteSimEventWindows.cpp)
    if (n == "stars")
        return harnessStars(a); // the star catalogue, the faint-star limit, the supernova (SatelliteSimStars.cpp)
    if ((n == "sensor" || n == "sensorscene") && phone::active())
        fail(n + ": no photo mode on a phone");
    if (n == "sensor")
        return harnessSensor(a); // photo mode: instrument, pointing, exposure, electrons (SatelliteSimPhoto.cpp)
    if (n == "sensorscene")
        return harnessSensorScene(a); // photo mode's extended scene as radiance (SatelliteSimPhotoScene.cpp)
    if (n == "eclipse") return SAT_OWN
    {
        const std::string kind = lower(pos(0));
        if (kind != "solar" && kind != "lunar")
            fail("eclipse: solar | lunar");
        const bool solar = kind == "solar";
        const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const double t = findEclipse(solar, now + 3600.0);
        if (t < 0.0)
            fail("eclipse: none found within 3 years");
        const double days = std::floor(t / 86400.0);
        simDayJ2000 = (int64_t)days;
        simSecInDay = t - days * 86400.0;
        // Lunar: the sub-lunar point. Solar: where the Sun -> Moon axis meets the Earth (the centre of the
        // shadow), else under the axis' nearest point. ECI -> ECEF by the Earth rotation angle (GMST).
        glm::dvec3 m = glm::normalize(moonGeoEciM(t));
        if (solar)
        {
            const glm::dvec3 M = moonGeoEciM(t), d = -glm::normalize(sunDirEciAt(t));
            const double R = 6371000.0, b = glm::dot(M, d), c = glm::dot(M, M) - R * R, disc = b * b - c;
            if (disc > 0.0)
                m = glm::normalize(M + d * (-b - std::sqrt(disc)));
            else    // a partial eclipse only: under the point of the shadow axis nearest the Earth
                m = glm::normalize(M - d * b);
        }
        const double th = earthRotationAngle(t), c = std::cos(th), s = std::sin(th);
        const glm::dvec3 e(c * m.x + s * m.y, -s * m.x + c * m.y, m.z);
        camSetEyeDir(e);
        obsHeightOffset = 2.0f;
        updatePositions(t, 0.0f);
        const glm::vec3 tgt = glm::vec3(moonDirENU);
        aimCameraAzEl(glm::degrees(std::atan2(tgt.x, tgt.y)), glm::degrees(std::asin(std::clamp(tgt.z, -1.0f, 1.0f))));
        r["t_j2000"] = t;
        r["lat_deg"] = obsLatDeg;
        r["lon_deg"] = obsLonDeg;
        r["sun_seen_fraction"] = moonEclipseSolarObs;
        char buf[160];
        snprintf(buf, sizeof(buf), "%s eclipse at j2000 %.0f s, observer %.2f, %.2f (Sun seen %.3f)", kind.c_str(), t,
                 obsLatDeg, obsLonDeg, moonEclipseSolarObs);
        r["message"] = buf;
        return Status::Done;
    }();

    // ── refraction: the air's profile at the eye and its table (2026-10-26, SatelliteSimRefraction.cpp); `refraction
    //    rebuild` builds the table now, on this frame (after a `set refraction.*`, a jump) ──
    if (n == "refraction") return SAT_OWN
    {
        if (lower(pos(0)) == "rebuild")
        {
            if (refrJob.valid())
                refrJob.get();   // drop a build of the old profile
            refrTable.valid = false;
            updateRefraction();
        }
        r["refraction"] = refractionJson();
        return Status::Done;
    }();

    // ── corona: the corona's structure now (SatelliteSimCorona.cpp) | cme [halo=1] [r=4] [days=60] (jump to the next CME
    //    whose front is r solar radii out) ──
    if (n == "corona") return SAT_OWN
    {
        if (lower(pos(0)) == "cme")
        {
            const bool wantHalo = c.num("halo", 0.0) > 0.5;
            const double rWant = c.num("r", 4.0);
            const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const double maxDays = c.num("days", 60.0);
            double found = -1.0;
            for (double t = now + 300.0; t < now + maxDays * 86400.0 && found < 0.0; t += 300.0)
            {
                fillCorona(t);
                for (int i = 0; i < coronaCmes; ++i)
                {
                    const glm::vec4 a = refrGpu.corCme[2 * i], b = refrGpu.corCme[2 * i + 1];
                    if ((b.x > 0.5f) == wantHalo && a.z >= rWant && a.z < rWant + 1.5f) { found = t; break; }
                }
            }
            if (found < 0.0)
                fail("corona cme: none within the search window");
            const double dd = std::floor(found / 86400.0);
            simDayJ2000 = (int64_t)dd;
            simSecInDay = found - dd * 86400.0;
            updatePositions(found, 0.0f);
            fillCorona(found);
        }
        r["corona"] = coronaJson();
        return Status::Done;
    }();

    // ── aurora: the activity now | next <kp> (jump to the peak of the next storm reaching it) | substorm
    //    (jump to ~10 min after the next substorm onset) | kp <v> (manual) | auto ──
    if (n == "aurora") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
        auto jumpTo = [&](double t)
        {
            const double days = std::floor(t / 86400.0);
            simDayJ2000 = (int64_t)days;
            simSecInDay = t - days * 86400.0;
            updatePositions(t, 0.0f);
        };
        if (sub == "kp")
        {
            auroraActivityAuto = 0.0f;
            auroraKpManual = (float)std::clamp(std::stod(pos(1)), 0.0, 11.0);
        }
        else if (sub == "auto")
            auroraActivityAuto = 1.0f;
        else if (sub == "next")
        {
            const double want = pos(1).empty() ? 7.0 : std::stod(pos(1));
            const double maxDays = c.num("days", 1100.0);
            double t = now + 3600.0, found = -1.0;
            for (; t < now + maxDays * 86400.0; t += 900.0)
                if (spaceWeatherKp(t, auroraStormRate) >= want) { found = t; break; }
            if (found < 0.0)
                fail("aurora next: no Kp >= " + pos(1) + " within the search window");
            // Climb to the storm's peak (within a day).
            double best = found, bestKp = spaceWeatherKp(found, auroraStormRate);
            for (double u = found; u < found + 86400.0; u += 600.0)
            {
                const double k = spaceWeatherKp(u, auroraStormRate);
                if (k > bestKp) { bestKp = k; best = u; }
            }
            auroraActivityAuto = 1.0f;
            jumpTo(best);
        }
        else if (sub == "substorm")
        {
            const double kpNow = auroraActivityAuto >= 0.5f ? -1.0 : (double)auroraKpManual;
            double found = -1.0;
            bool wasOn = spaceWeatherAt(now, auroraStormRate, kpNow).subMinutes >= 0.0;
            for (double t = now + 60.0; t < now + 3.0 * 86400.0; t += 60.0)
            {
                const SpaceWeather w = spaceWeatherAt(t, auroraStormRate, kpNow);
                const bool on = w.subMinutes >= 0.0 && w.subMinutes < 2.0;
                if (on && !wasOn && w.subI >= 0.0)
                {
                    const SpaceWeather w10 = spaceWeatherAt(t + 600.0, auroraStormRate, kpNow);
                    if (w10.subI >= c.num("min", 0.4)) { found = t + 600.0; break; }
                }
                wasOn = on;
            }
            if (found < 0.0)
                fail("aurora substorm: none found within 3 days");
            jumpTo(found);
        }
        else if (!sub.empty())
            fail("aurora: [next <kp> [days=]] | substorm [min=] | kp <v> | auto");
        const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
        spaceWeather_ = spaceWeatherAt(tNow, auroraStormRate, auroraActivityAuto >= 0.5f ? -1.0 : (double)auroraKpManual);
        r["aurora"] = auroraStateJson();
        r["t_j2000"] = tNow;
        char buf[200];
        snprintf(buf, sizeof(buf), "Kp %.2f (G%d)%s, substorm %.2f at %.0f min", spaceWeather_.kp,
                 geomagStormScale(spaceWeather_.kp), auroraActivityAuto >= 0.5f ? "" : " manual", spaceWeather_.subI,
                 spaceWeather_.subMinutes);
        r["message"] = buf;
        return Status::Done;
    }();

    if (n == "camera") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        auto targetOf = [&](const std::string &name, int &track, int &planet)
        {
            const std::string t = lower(name);
            planet = -1;
            if (t == "off" || t == "none")
                track = 0;
            else if (t == "sel" || t == "selection" || t == "sat")
                track = 1;
            else if (t == "sun")
                track = 2;
            else if (t == "moon")
                track = 3;
            else
            {
                track = 4;
                for (int i = 0; i < kPlanetCount; ++i)
                    if (ieq(t, kPlanetNames[i]))
                        planet = i;
                if (planet < 0)
                {
                    const int si = starIndexByName(name); // a star's name or designation (SatelliteSimStars.cpp)
                    if (si >= 0)
                        planet = kPlanetBodyCount + si; // (harnessLookDir: past the planets and their moons)
                }
                if (planet < 0)
                    fail("camera: unknown target '" + name + "' (sun, moon, sel, a planet or star name, off)");
            }
        };
        if (sub == "look" || sub == "track")
        {
            int track, planet;
            targetOf(pos(1), track, planet);
            glm::vec3 d;
            if (track != 0 && !harnessLookDir(track, planet, d))
                fail("camera " + sub + ": nothing selected");
            if (track != 0)
                aimCameraAzEl(azDegOf(d), elDegOf(d));
            harnessTrack_ = sub == "track" ? track : 0;
            harnessTrackPlanet_ = planet;
            stopTrack(); // the player's Track lock and this explicit aim would fight for the camera
        }
        else if (!sub.empty())
            fail("camera: unknown subcommand '" + sub + "' (look, track, or az= el= fov= roll=)");
        if (c.has("az") || c.has("el"))
        {
            harnessTrack_ = 0;
            stopTrack(); // an explicit aim outranks the Track lock (and would be overwritten by it)
            aimCameraAzEl((float)c.num("az", camera.azDeg), (float)c.num("el", camera.elDeg));
        }
        if (c.has("fov"))
            camera.fovYDeg = glm::clamp((float)c.num("fov", camera.fovYDeg), SkyCamera::kMinFovDeg, SkyCamera::kMaxFovDeg);
        if (c.has("roll"))
            camSetRoll(c.num("roll", camera.rollDeg));
        r["az_deg"] = camera.azDeg;
        r["el_deg"] = camera.elDeg;
        r["fov_y_deg"] = camera.fovYDeg;
        r["roll_deg"] = camera.rollDeg;
        char buf[112];
        snprintf(buf, sizeof(buf), "az %.2f el %.2f fov %.2f roll %.2f%s", camera.azDeg, camera.elDeg, camera.fovYDeg,
                 camera.rollDeg, harnessTrack_ ? " (tracking)" : "");
        r["message"] = buf;
        return Status::Done;
    }();

    // ── selection / follow ──────────────────────────────────────────────────────
    if (n == "select") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        // A roster satellite destroyed or re-entered by now cannot be selected (selectSatellite ignores it): an error,
        // not "selected" with the previous selection left standing (2026-10-20).
        auto selectOrFail = [&](int idx, const char *what) {
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            double tGone = 0.0;
            const int fate = idx >= 0 && idx < (int)activeSatCount ? rosterFateAt((uint32_t)idx, tNow, &tGone) : 0;
            if (fate >= 2)
            {
                char b[64];
                const double h = (tNow - tGone) / 3600.0;
                if (h < 0.0) // not launched yet: its launch is ahead
                    snprintf(b, sizeof(b), "in %.1f h", -h);
                else
                    snprintf(b, sizeof(b), "%.1f h ago", h);
                fail(std::string(what) + ": satellite " + std::to_string(idx) + " is " + rosterFateName(fate) + " (" + b + ")");
            }
            selectSatellite(idx);
            if (selectedSatIndex != idx)
                fail(std::string(what) + ": satellite " + std::to_string(idx) + " could not be selected");
        };
        std::string pickedWhat;
        if (sub == "none")
        {
            selectedSatIndex = -1;
            selectedPlanetIndex = -1;
            selectedStarIndex = -1;
            selectedMoonBase = -1;
            selectedMoon = false;
        }
        else if (sub == "moon")
            selectMoon(); // (2026-12-15) the Moon itself, as a click on its disc
        else if (sub == "pick")
        {
            // select pick <x> <y>: the whole click chain at a frame pixel (comet, Moon-base glint, planet / Galilean moon,
            // star, satellite), as a mouse click there does (2026-10-28).
            if (!ctx_)
                fail("select pick: no device");
            const float W = (float)ctx_->swapExtent.width, H = (float)ctx_->swapExtent.height;
            const std::string what = pickAndSelectAt((float)parseNum(pos(1), "select pick x"), (float)parseNum(pos(2), "select pick y"), W, H);
            pickedWhat = what.empty() ? "nothing" : what;
        }
        else if (sub == "moonbase")
        {
            // select moonbase [<index>|<name part>]: a lunar base's glint (default the first drawn, else base 0).
            int bi = -1;
            if (c.pos.size() > 1)
            {
                const std::string q = pos(1);
                for (int i = 0; i < (int)lunarBases_.size() && bi < 0; ++i)
                    if (q == std::to_string(i) || lunarBases_[(size_t)i].name.find(q) != std::string::npos ||
                        ieq(q, lunarBases_[(size_t)i].shortName.c_str()))
                        bi = i;
            }
            else
            {
                for (int i = 0; i < (int)moonBaseNow_.size() && bi < 0; ++i)
                    if (moonBaseNow_[(size_t)i].drawn)
                        bi = i;
                if (bi < 0 && !lunarBases_.empty())
                    bi = 0;
            }
            if (bi < 0)
                fail("select moonbase: no such base (" + std::to_string(lunarBases_.size()) + " loaded)");
            selectedSatIndex = -1;
            selectedPlanetIndex = -1;
            selectedCometIndex = -1;
            selectedStarIndex = -1;
            selectedMoonBase = bi;
            formatSelectedMoonBaseInfo();
        }
        else if (sub == "sat")
        {
            const int idx = (int)parseNum(pos(1), "select sat");
            if (idx < 0 || idx >= (int)satOrbits.size())
                fail("select sat: index out of range (0.." + std::to_string(satOrbits.size() - 1) + ")");
            selectOrFail(idx, "select sat");
        }
        else if (sub == "at")
        {
            // select at <x> <y>: the click pick (meshes on their bounding circle, else the nearest sprite), px from
            // the top-left of the frame.
            if (!ctx_)
                fail("select at: no device");
            const float W = (float)ctx_->swapExtent.width, H = (float)ctx_->swapExtent.height;
            const int idx = pickSatelliteAt((float)parseNum(pos(1), "select at x"), (float)parseNum(pos(2), "select at y"), W, H);
            if (idx < 0)
                fail("select at: no satellite there");
            selectSatellite(idx);
        }
        else if (sub == "const" || sub == "constellation")
        {
            int ci = -1;
            for (int i = 0; i < (int)constellations.size(); ++i)
                if (ieq(constellations[i].name, pos(1).c_str()))
                    ci = i;
            if (ci < 0)
                fail("select const: no constellation '" + pos(1) + "' (see `const list`)");
            int idx;
            if (c.has("n"))
            {
                const int k = (int)c.num("n", 0);
                if (k < 0 || k >= (int)constellations[ci].orbitCount)
                    fail("select const: n out of range");
                idx = (int)constellations[ci].orbitStart + k;
            }
            else
                idx = pickViewerSatellite(ci); // the member highest in the observer's sky
            if (idx < 0)
                fail("select const: constellation has no satellites");
            selectOrFail(idx, "select const");
        }
        else if (sub == "planet")
        {
            int pi = -1;
            for (int i = 0; i < kPlanetBodyCount; ++i)
                if (ieq(pos(1), planetBodyName(i)))
                    pi = i;
            if (pi < 0)
                fail("select planet: unknown planet '" + pos(1) + "'");
            selectedPlanetIndex = pi;
            selectedSatIndex = -1;
            selectedStarIndex = -1;
            formatSelectedPlanetInfo();
        }
        else if (sub == "star")
        {
            // select star <name>: a proper name ("Betelgeuse"), a designation ("Alpha Orionis"), HIP n or HR n.
            std::string nm;
            for (size_t i = 1; i < c.pos.size(); ++i)
                nm += (i > 1 ? " " : "") + c.pos[i];
            const int si = starIndexByName(nm);
            if (si < 0)
                fail("select star: no star '" + nm + "'");
            selectedPlanetIndex = -1;
            selectedSatIndex = -1;
            selectedCometIndex = -1;
            selectedStarIndex = si;
            formatSelectedStarInfo(si);
        }
        else
            fail("select: sat <i> | const <name> [n=<k>] | planet <name> | star <name> | moonbase [<i>|<name>] | moon | pick <x> <y> | none");
        if (selectedSatIndex < 0 && !(sub == "pick" && (selectedMoonBase >= 0 || selectedMoon)))
            stopTrack(); // deselected, or switched to a planet: there is no orbit left to lock onto
        r = harnessStateJson()["selection"];
        std::string msg = "selected";
        if (r.contains("constellation"))
            msg += " " + r["constellation"].get<std::string>() + " #" + std::to_string(r["n"].get<int>()) +
                   " (sat " + std::to_string(r["sat"].get<int>()) + ")" +
                   (rosterMemberName((uint32_t)r["sat"].get<int>()) ? std::string(": ") + rosterMemberName((uint32_t)r["sat"].get<int>())
                                                                       : std::string());
        if (r.contains("planet"))
            msg += " " + r["planet"].get<std::string>();
        if (r.contains("moonbase"))
            msg += " " + r["moonbase"].get<std::string>();
        if (r.contains("star"))
            msg += " " + r["star"].get<std::string>();
        if (r.contains("moon"))
            msg += " Moon";
        if (r.empty())
            msg = "selection cleared";
        if (!pickedWhat.empty())
            r["picked"] = pickedWhat;
        r["message"] = msg;
        return Status::Done;
    }();
    if (n == "follow") return SAT_OWN
    {
        // fly=on (review 22): the UI's Go to / Exit flight instead of the jump; `wait seconds` / frames to watch it.
        const bool fly = c.has("fly") && lower(c.str("fly")) == "on";
        if (lower(pos(0)) == "off")
        {
            stopFollow(fly);
            r["message"] = fly ? "follow off (flying home)" : "follow off";
            return Status::Done;
        }
        if (lower(pos(0)) == "log")
        {
            // follow log on | off [name=followlog] [top=12]: per-frame camera vs object (offset, view and camera in
            // the object's frame, the frame's axis turn), written to captures/<name>.followlog.json; the result
            // ranks the largest per-frame changes of each, with the object's kind before / after.
            const std::string w = lower(pos(1));
            if (w == "on")
            {
                followLog_.clear();
                followLogOn_ = true;
                r["message"] = "follow log on";
                return Status::Done;
            }
            followLogOn_ = false;
            const std::string name = c.has("name") ? c.str("name") : std::string("followlog");
            const int top = (int)c.num("top", 12.0);
            nlohmann::json rows = nlohmann::json::array();
            auto v3 = [](const glm::dvec3 &v) { return nlohmann::json::array({v.x, v.y, v.z}); };
            for (const FollowLogRow &w2 : followLog_)
                rows.push_back({{"t", w2.t}, {"dt", w2.dt}, {"sat", w2.sat}, {"kind", w2.kind}, {"stage", w2.stage},
                                {"key", w2.key}, {"off", v3(w2.off)}, {"cam", v3(w2.camRel)}, {"view", v3(w2.view)},
                                {"view_obj_deg", w2.viewObjDeg}, {"dist", w2.dist}, {"hand_m", w2.handM}, {"flight", w2.flight}, {"T", v3(w2.T)}, {"Traw", v3(w2.Traw)}});
            if (harnessRunner_)
            {
                std::ofstream f(harnessRunner_->runDir() + "/captures/" + name + ".followlog.json");
                f << rows.dump();
            }
            struct Ev { double v; size_t i; };
            std::vector<Ev> eOff, eCam, eView, eVO, eDist, eT;
            for (size_t i = 1; i < followLog_.size(); ++i)
            {
                const FollowLogRow &a2 = followLog_[i - 1], &b2 = followLog_[i];
                if (b2.flight != 0 || a2.flight != 0)
                    continue;
                const double L = std::max(glm::length(a2.off), 1.0);
                eOff.push_back({glm::length(b2.off - a2.off) / L, i});
                eCam.push_back({glm::length(b2.camRel - a2.camRel) / std::max(glm::length(a2.camRel), 1.0), i});
                eView.push_back({glm::degrees(std::acos(std::clamp(glm::dot(a2.view, b2.view), -1.0, 1.0))), i});
                eVO.push_back({std::abs(b2.viewObjDeg - a2.viewObjDeg), i});
                eDist.push_back({std::abs(b2.dist - a2.dist) / std::max(a2.dist, 1.0), i});
                eT.push_back({glm::degrees(std::acos(std::clamp(glm::dot(a2.T, b2.T), -1.0, 1.0))), i});
            }
            auto rank = [&](std::vector<Ev> &e) {
                std::sort(e.begin(), e.end(), [](const Ev &x, const Ev &y) { return x.v > y.v; });
                nlohmann::json o = nlohmann::json::array();
                for (int k = 0; k < top && k < (int)e.size(); ++k)
                {
                    const FollowLogRow &a2 = followLog_[e[k].i - 1], &b2 = followLog_[e[k].i];
                    o.push_back({{"v", e[k].v}, {"frame", e[k].i}, {"t", b2.t}, {"kind", {a2.kind, b2.kind}},
                                 {"stage", {a2.stage, b2.stage}}, {"key_changed", a2.key != b2.key}, {"sat_changed", a2.sat != b2.sat},
                                 {"dist", b2.dist}, {"hand_m", b2.handM}});
                }
                return o;
            };
            r["rows"] = followLog_.size();
            r["file"] = name + ".followlog.json";
            r["offset_rel"] = rank(eOff);
            r["cam_rel"] = rank(eCam);
            r["view_deg"] = rank(eView);
            r["view_obj_deg"] = rank(eVO);
            r["dist_rel"] = rank(eDist);
            r["frame_turn_deg"] = rank(eT);
            r["message"] = "follow log: " + std::to_string(followLog_.size()) + " rows";
            followLog_.clear();
            return Status::Done;
        }
        if (lower(pos(0)) == "stay")
        {
            // Leave Go to where the camera is: a free observer there (the HUD's "Stay here", KB_FOLLOW_STAY).
            if (!followActive)
                fail("follow stay: not following");
            stopFollowHere();
            r["message"] = "follow off (staying here)";
            r["alt_km"] = obsHeightOffset / 1000.0;
            return Status::Done;
        }
        if (lower(pos(0)) == "return")
        {
            // Following: fly back to the default offset; else follow the last object again (the HUD's Return /
            // "Go to ... again", KB_FOLLOW_RETURN).
            std::string m;
            if (!followReturn(&m))
                fail("follow return: " + (m.empty() ? std::string("nothing to return to") : m));
            r["message"] = m;
            return Status::Done;
        }
        const int idx = c.has("sat") ? (int)c.num("sat", -1) : selectedSatIndex;
        if (idx < 0 || idx >= (int)satOrbits.size())
            fail("follow: select a satellite first (or sat=<i>)");
        if (!isFollowing(idx))
            startFollow(idx, fly);
        if (!followActive)
            fail("follow: this satellite's type has no geometry model");
        if (c.has("offset"))
        {
            double x, y, z;
            if (sscanf(c.str("offset").c_str(), "%lf,%lf,%lf", &x, &y, &z) != 3)
                fail("follow: offset=<along>,<cross>,<radial> in metres");
            followOffset = glm::dvec3(x, y, z);
            followDefaultSideOffset = false; // (an explicit offset: as given)
            updateFollow(0.0f);
        }
        // toward=observer|sun [dist=<m>] [side=<deg>] [lift=<deg>]: put the camera `dist` metres from the satellite
        // on its line to the parked ground observer (the side, and the flare, the observer sees) or to the Sun,
        // rotated `side` degrees about the radial and `lift` degrees toward the radial, and aim at the satellite.
        if (c.has("toward"))
        {
            const std::string w = lower(c.str("toward"));
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const double th = earthRotationAngle(tNow), ct = std::cos(th), st = std::sin(th);
            auto toEcef = [&](glm::dvec3 v) { return glm::dvec3(ct * v.x + st * v.y, -st * v.x + ct * v.y, v.z); };
            const SatOrbitState so = satOrbitStateAt(orbitElemsOf(satOrbits[followSatIndex]), tNow);
            const glm::dvec3 P = toEcef(so.posEci), Rh = glm::normalize(P);
            glm::dvec3 Th = toEcef(so.velocity);
            const glm::dvec3 Nh = glm::normalize(glm::cross(Rh, Th));
            Th = glm::cross(Nh, Rh);
            glm::dvec3 d;
            if (w == "observer")
                d = glm::normalize(followHomeEcef() - P);
            else if (w == "sun")
                d = glm::normalize(toEcef(glm::dvec3(sunDirECI)));
            else
                fail("follow: toward=observer|sun");
            glm::dvec3 o(glm::dot(d, Th), glm::dot(d, Nh), glm::dot(d, Rh));
            const double side = glm::radians(c.num("side", 0.0)), lift = glm::radians(c.num("lift", 0.0));
            o = glm::dvec3(std::cos(side) * o.x - std::sin(side) * o.y, std::sin(side) * o.x + std::cos(side) * o.y, o.z);
            const double hl = std::sqrt(o.x * o.x + o.y * o.y);
            const double el = std::atan2(o.z, hl) + lift;
            const glm::dvec3 hd = hl > 1e-9 ? glm::dvec3(o.x / hl, o.y / hl, 0.0) : glm::dvec3(1.0, 0.0, 0.0);
            o = std::cos(el) * hd + glm::dvec3(0.0, 0.0, std::sin(el));
            followOffset = o * c.num("dist", 300.0);
            followDefaultSideOffset = false;
            followAimLock = true;
            updateFollow(0.0f);
            followAimLock = false;
            if (lower(c.str("look")) == "observer")
            {
                // Look away from the satellite, at the parked ground observer (down a Reflect beam to its site).
                camSetLookDir(followHomeEcef() - followObsEcef, 89.0);
                updateFollow(0.0f);
            }
        }
        else if (c.has("aimat"))
        {
            // aimat=<along>,<cross>,<radial>: look at that point of the satellite's frame (m from the satellite),
            // e.g. a formation's centroid from `cluster`.
            double x, y, z;
            if (sscanf(c.str("aimat").c_str(), "%lf,%lf,%lf", &x, &y, &z) != 3)
                fail("follow: aimat=<along>,<cross>,<radial> in metres");
            updateFollow(0.0f);
            const glm::dvec3 tgt = followLastP + x * followBasisT + y * followBasisN + z * followBasisR;
            camSetLookDir(tgt - followObsEcef, 89.0);
            updateFollow(0.0f);
        }
        else if (c.has("aim") && lower(c.str("aim")) == "sat")
        {
            followAimLock = true; // look at the satellite once, then free (the view holds in its frame)
            updateFollow(0.0f);
            followAimLock = false;
        }
        r["sat"] = followSatIndex;
        r["offset_m"] = {followOffset.x, followOffset.y, followOffset.z};
        r["message"] = followLabel;
        return Status::Done;
    }();
    // ── track (the selection panel's Track button) ────────────────────────────────────────────────
    // `track on|off` is the PLAYER's camera lock (startTrack/stopTrack/updateTrack): the observer stays
    // put and only the aim follows the selected satellite, so the wheel still zooms. Not to be confused
    // with `camera track <target>`, which is this harness's own aim-every-frame. No argument = toggle.
    // Needs a satellite selection; `select none`, `select planet`, `camera az=|el=|look|track`, `follow`
    // and any scripted camera key all release it.
    // `viewer [aim=free|observer|toward|sun] [light=live|studio] [glare=on|off] [shadows=on|off] [dist=<radii>]`
    // — the 3D view's own controls (its chips and RENDER section) for a `ui open viewer` capture.
    // aim=observer is the Observer chip: the satellite from the ground observer's direction, where the
    // glare (2026-09-26) shows the glints of the flare the observer sees. aim=sun (harness only) looks from
    // the Sun's side, where a Sun-facing array glints. dist is in model radii.
    // ── flares (release cinematic scouting) ─────────────────────────────────────────────────────────
    // `flares "<constellation>" [window=600] [step=5] [minel=10] [top=10] [maxmag=]`: the CPU photometry
    // (evalSatTraceRow, the trace window's evaluator) over every member of a constellation that is above
    // `minel` at some step in the next `window` seconds of sim time, for the ground observer; returns the
    // `top` brightest peaks (refined to 0.1 s) with time, magnitude after extinction, az/el, phase and the
    // dominant lobe. Model types only. For finding a satellite flare to frame.
    // `cluster [sat=<i>]`: the formation cluster of a satellite (default: the selection) at the current sim time —
    // each member's offset from the given satellite in its along-track / cross-track / radial frame (m, CPU double)
    // and their centroid. For framing follow shots on a formation's centre (the release cinematic).
    if (n == "cluster") return SAT_OWN
    {
        const int idx = c.has("sat") ? (int)c.num("sat", -1) : selectedSatIndex;
        if (idx < 0 || idx >= (int)satOrbits.size())
            fail("cluster: select a satellite first (or sat=<i>)");
        const ConstellationConfig &cc = constellations[satOrbits[idx].constIdx];
        const int C = std::max(1, cc.clusterSize);
        const int first = (int)cc.orbitStart + ((idx - (int)cc.orbitStart) / C) * C;
        const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const SatOrbitState s0 = satOrbitStateAt(orbitElemsOf(satOrbits[idx]), tNow);
        const glm::dvec3 Rh = glm::normalize(s0.posEci);
        const glm::dvec3 Nh = glm::normalize(glm::cross(Rh, s0.velocity));
        const glm::dvec3 Th = glm::cross(Nh, Rh);
        json mem = json::array();
        glm::dvec3 sum(0.0);
        int cnt = 0;
        for (int k = first; k < first + C && k < (int)cc.orbitStart + (int)cc.orbitCount; ++k)
        {
            const glm::dvec3 d = satOrbitStateAt(orbitElemsOf(satOrbits[k]), tNow).posEci - s0.posEci;
            const glm::dvec3 o(glm::dot(d, Th), glm::dot(d, Nh), glm::dot(d, Rh));
            mem.push_back({{"sat", k}, {"offset_m", {o.x, o.y, o.z}}});
            sum += o;
            ++cnt;
        }
        const glm::dvec3 cen = sum / (double)std::max(1, cnt);
        r["members"] = mem;
        r["centroid_m"] = {cen.x, cen.y, cen.z};
        r["first"] = first;
        r["message"] = "cluster of " + std::to_string(cnt) + " from sat " + std::to_string(first);
        return Status::Done;
    }();
    // `trace [refine=0|1] [at=<t_j2000>] [sweep=<s>] [step=0.02] [above=-5] [export=1]` (2026-12-11,
    // issue_20261211_182627): retraces the selection's pass as the Trace window does (computeSelectedTrace, opens it)
    // and returns its numbers: rows (grid + refined), grid spacing, the PASS peak, the retrace's cost; at `at`
    // (default now) the nearest row, the curve interpolated there, the NOW value (evalSatTraceRow at `at`) and, for a
    // ground-site mirror, its lock window (target, previous target, start, turn length); `sweep` > 0 = a fine sweep
    // of evalSatTraceRow over at +- sweep s every `step` s (peak, seconds brighter than `above`); `export=1` writes
    // the CSV. `refine=` sets traceRefine for this and later traces (0 = the 400-row grid alone).
    if (n == "trace") return SAT_OWN
    {
        if (selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size())
            fail("trace: select a satellite first");
        if (c.has("refine"))
            traceRefine = c.num("refine", 1.0) != 0.0;
        computeSelectedTrace();
        if (!traceValid)
            fail(std::string("trace: ") + traceStatus);
        const SatelliteType &type = satTypes[satOrbits[selectedSatIndex].typeIdx];
        auto magJ = [](double m) { return std::isfinite(m) ? json(m) : json(nullptr); };
        r["rows"] = (int)traceRows.size();
        r["refined_rows"] = traceRefinedRows;
        r["refine"] = traceRefine;
        r["t0"] = traceT0;
        r["t1"] = traceT1;
        r["grid_spacing_s"] = (traceT1 - traceT0) / (kTraceSamples - 1);
        r["peak_mag"] = magJ(tracePeakMag);
        r["peak_t"] = tracePeakT;
        r["retrace_ms"] = traceRetraceMs;
        const double at = c.num("at", (double)simDayJ2000 * 86400.0 + simSecInDay);
        r["at"] = at;
        size_t near = 0;
        for (size_t i = 1; i < traceRows.size(); ++i)
            if (std::abs(traceRows[i].tJ2000 - at) < std::abs(traceRows[near].tJ2000 - at))
                near = i;
        r["row_nearest"] = {{"t", traceRows[near].tJ2000}, {"dt_s", traceRows[near].tJ2000 - at},
                            {"mag", magJ(traceRows[near].magApparent)}};
        json curve = nullptr;
        for (size_t i = 0; i + 1 < traceRows.size(); ++i)
            if (traceRows[i].tJ2000 <= at && at <= traceRows[i + 1].tJ2000)
            {
                const SatTraceRow &a = traceRows[i], &b = traceRows[i + 1];
                if (std::isfinite(a.magApparent) && std::isfinite(b.magApparent))
                {
                    const double f = (at - a.tJ2000) / std::max(b.tJ2000 - a.tJ2000, 1e-12);
                    curve = a.magApparent + (b.magApparent - a.magApparent) * f;
                }
                break;
            }
        r["curve_at"] = curve;
        const SatTraceRow now = evalSatTraceRow(traceSetup, type.groups, type.lobes, &type.occlusion, at);
        r["now"] = {{"mag", magJ(now.magApparent)}, {"mag_above", magJ(now.mag)}, {"el", now.elevationDeg},
                    {"az", now.azimuthDeg}, {"range_m", now.rangeM}, {"phase", now.phaseDeg}, {"lobe", now.dominantLobe}};
        if (traceSetup.groundSite)
        {
            const SatGroundSiteResult w = satGroundSiteIdeal(traceSetup.groundAim, traceSetup.orbit,
                                                             (uint32_t)traceSetup.satelliteIndex, at, sunDirEciAt(at));
            auto name = [&](int k) { return k >= 0 && k < kNumReflectorTargets ? json(reflectorName[k]) : json("stow"); };
            const auto timeJ = [](double v) { return std::abs(v) < 1e17 ? json(v) : json(nullptr); };
            r["aim"] = {{"target", w.target}, {"target_name", name(w.target)}, {"prev_target", w.prevTarget},
                        {"prev_name", name(w.prevTarget)}, {"next_target", w.nextTarget}, {"next_name", name(w.nextTarget)},
                        {"target_end_t", w.target >= 0 ? json(w.targetEndT) : json(nullptr)},
                        {"prev_end_t", timeJ(w.prevEndT)}, {"next_start_t", timeJ(w.nextStartT)}};
        }
        const double sweep = c.num("sweep", 0.0);
        if (sweep > 0.0)
        {
            const double step = std::max(0.001, c.num("step", 0.02)), above = c.num("above", -5.0);
            double pk = INFINITY, pkT = at, first = NAN, last = NAN, aboveS = 0.0;
            int samples = 0;
            for (double t = at - sweep; t <= at + sweep + 1e-9; t += step, ++samples)
            {
                const double m = evalSatTraceRow(traceSetup, type.groups, type.lobes, &type.occlusion, t).magApparent;
                if (m < pk)
                    pk = m, pkT = t;
                if (m < above)
                {
                    aboveS += step;
                    if (std::isnan(first))
                        first = t;
                    last = t;
                }
            }
            r["sweep"] = {{"peak_mag", magJ(pk)}, {"peak_t", pkT}, {"step_s", step}, {"samples", samples},
                          {"above", above}, {"above_s", aboveS}, {"first_t", magJ(first)}, {"last_t", magJ(last)}};
        }
        if (c.num("export", 0.0) != 0.0)
        {
            exportTrace();
            // `tag=x`: the file renamed to ..._x.csv, so two exports of one pass (refine=0 / 1) both stay.
            const std::string tag = c.str("tag", "");
            const std::string wrote = traceExportStatus;
            if (!tag.empty() && wrote.rfind("Wrote traces/", 0) == 0)
            {
                const std::filesystem::path p = std::filesystem::path(userDataDir_) / "traces" / wrote.substr(13);
                std::filesystem::path q = p;
                q.replace_filename(p.stem().string() + "_" + tag + ".csv");
                std::error_code ec;
                std::filesystem::rename(p, q, ec);
                r["export_path"] = (ec ? p : q).string();
            }
            r["export"] = wrote;
        }
        char buf[160];
        snprintf(buf, sizeof(buf), "%d rows (%d refined), peak %.2f, %.1f ms", (int)traceRows.size(), traceRefinedRows,
                 tracePeakMag, traceRetraceMs);
        r["message"] = buf;
        return Status::Done;
    }();
    if (n == "flares") return SAT_OWN
    {
        int ci = -1;
        for (int i = 0; i < (int)constellations.size(); ++i)
            if (ieq(constellations[i].name, pos(0).c_str()))
                ci = i;
        if (ci < 0)
            fail("flares: no constellation '" + pos(0) + "' (see `const list`)");
        if (followActive)
            fail("flares: not in follow mode (the observer must be on the ground)");
        const ConstellationConfig &cc = constellations[ci];
        if (cc.typeIdx >= satTypes.size())
            fail("flares: bad type");
        const SatelliteType &type = satTypes[cc.typeIdx];
        if (const char *why = photometryUnsupportedReason(type))
            fail(std::string("flares: ") + why);
        const double window = c.num("window", 600.0), step = std::max(0.2, c.num("step", 5.0));
        const double minEl = c.num("minel", 10.0);
        const int top = (int)c.num("top", 10.0);
        const double t0 = (double)simDayJ2000 * 86400.0 + simSecInDay;
        SatTraceSetup s;
        s.lobeBudget = type.lobeBudget;
        s.occlusion = false;
        s.obsDirEcef = glm::dvec3(obsDir);
        s.obsRadiusM = (double)obsEyeRadiusM();
        s.flareTiltRad = (double)glm::radians(flareMitigationTiltDeg);
        s.extinctionK = extinctionCoeff;
        s.groundSite = attUsesGroundSite(type.groups);
        if (s.groundSite)
            s.groundAim = groundSiteAim();
        struct Peak { int sat; double t, mag, el, az, phase, range; int lobe; double contrast = 0.0; };
        std::vector<Peak> peaks;
        const int nSteps = (int)std::ceil(window / step);
        const bool azFilter = c.has("az");
        const double azC = c.num("az", 0.0), azW = c.num("azw", 30.0);
        auto azOk = [&](double az) { return !azFilter || std::abs(std::remainder(az - azC, 360.0)) <= azW; };
        const double sinMin = std::sin(glm::radians(minEl));
        for (uint32_t k = 0; k < cc.orbitCount; ++k)
        {
            const int si = (int)cc.orbitStart + (int)k;
            s.orbit = orbitElemsOf(satOrbits[si]);
            s.satelliteIndex = si;
            // Cheap elevation prefilter on the orbit alone.
            bool any = false;
            for (int i = 0; i <= nSteps && !any; i += 4)
            {
                const double t = t0 + std::min(window, i * step);
                const glm::dvec3 o = observerEciAt(s.obsDirEcef, s.obsRadiusM, t);
                const glm::dvec3 d = satOrbitStateAt(s.orbit, t).posEci - o;
                any = glm::dot(d, glm::normalize(o)) > (sinMin - 0.15) * glm::length(d);
            }
            if (!any)
                continue;
            Peak best{si, 0.0, INFINITY, 0, 0, 0, 0, -1, 0.0};
            for (int i = 0; i <= nSteps; ++i)
            {
                const SatTraceRow rw = evalSatTraceRow(s, type.groups, type.lobes, nullptr, t0 + std::min(window, i * step));
                if (rw.elevationDeg >= minEl && azOk(rw.azimuthDeg) && std::isfinite(rw.magApparent) && rw.magApparent < best.mag)
                    best = {si, rw.tJ2000, rw.magApparent, rw.elevationDeg, rw.azimuthDeg, rw.phaseDeg, rw.rangeM, rw.dominantLobe, 0.0};
            }
            if (!std::isfinite(best.mag))
                continue;
            for (double t = best.t - step; t <= best.t + step; t += 0.1) // refine
            {
                if (t < t0 || t > t0 + window)
                    continue;
                const SatTraceRow rw = evalSatTraceRow(s, type.groups, type.lobes, nullptr, t);
                if (rw.elevationDeg >= minEl && azOk(rw.azimuthDeg) && std::isfinite(rw.magApparent) && rw.magApparent < best.mag)
                    best = {si, rw.tJ2000, rw.magApparent, rw.elevationDeg, rw.azimuthDeg, rw.phaseDeg, rw.rangeM, rw.dominantLobe, 0.0};
            }
            // Contrast: how much fainter it is `half` seconds either side (a flare's rise and fall).
            const double half = c.num("half", 15.0);
            double side = INFINITY;
            for (double dt : {-half, half})
            {
                const SatTraceRow rw = evalSatTraceRow(s, type.groups, type.lobes, nullptr, best.t + dt);
                side = std::min(side, std::isfinite(rw.magApparent) ? rw.magApparent : 99.0);
            }
            best.contrast = side - best.mag;
            if (best.t - t0 < half || t0 + window - best.t < half)
                best.contrast = 0.0; // at the window's edge: not a peak
            peaks.push_back(best);
        }
        const bool byContrast = lower(c.str("sort")) == "contrast";
        std::sort(peaks.begin(), peaks.end(), [&](const Peak &a, const Peak &b) {
            return byContrast ? a.mag - a.contrast < b.mag - b.contrast : a.mag < b.mag;
        });
        nlohmann::json arr = nlohmann::json::array();
        for (int i = 0; i < (int)peaks.size() && i < top; ++i)
        {
            const Peak &p = peaks[i];
            char tb[32];
            formatSimClock(p.t, tb, sizeof(tb), false);
            arr.push_back({{"sat", p.sat}, {"n", p.sat - (int)cc.orbitStart}, {"t_from_now_s", p.t - t0}, {"utc_hms", tb},
                           {"j2000_s", p.t}, {"mag", p.mag}, {"el_deg", p.el}, {"az_deg", p.az}, {"phase_deg", p.phase},
                           {"range_km", p.range / 1000.0}, {"lobe", p.lobe}, {"contrast_mag", p.contrast}});
        }
        r["peaks"] = arr;
        r["candidates"] = (int)peaks.size();
        r["message"] = std::to_string(peaks.size()) + " satellites above " + std::to_string((int)minEl) + " deg; brightest " +
                       (peaks.empty() ? std::string("-") : std::to_string(peaks[0].mag));
        return Status::Done;
    }();
    // bulkexport const=<name part> [window=24h|7d] [cadence=10|30|60] (2026-10-22): Settings > Photometry > BULK EXPORT
    // from a script (startBulkExport, the same worker); waits until it finishes and reports its status line.
    if (n == "bulkexport") return SAT_OWN
    {
        if (a.frame == 0)
        {
            if (bulkRunning.load())
                fail("bulkexport: an export is already running");
            const std::string want = lower(c.str("const"));
            bulkSource = -1;
            for (int i = 0; i < (int)constellations.size() && !want.empty(); ++i)
                if (lower(constellations[i].name).find(want) != std::string::npos) { bulkSource = i; break; }
            if (!want.empty() && bulkSource < 0)
                fail("bulkexport: no constellation matches const=" + want);
            const std::string w = lower(c.has("window") ? c.str("window") : std::string("24h"));
            bulkWindowIdx = (w == "7d") ? 1 : 0;
            const std::string cd = c.has("cadence") ? c.str("cadence") : std::string("60");
            bulkCadenceIdx = cd == "10" ? 0 : cd == "30" ? 1 : 2;
            bulkStatus[0] = 0;
            startBulkExport();
            if (!bulkRunning.load() && bulkStatus[0])
                fail(std::string("bulkexport: ") + bulkStatus);
            return Status::Pending;
        }
        if (bulkRunning.load())
            return Status::Pending;
        std::lock_guard<std::mutex> lk(bulkMutex);   // the worker's final message (the panel copies it only while drawn)
        r["message"] = bulkResult;
        return Status::Done;
    }();
    if (n == "lobex") return SAT_OWN
    {
        // The lobe explorer (SatelliteSimLobeExplorer.cpp): options on the first frame, then wait for the map.
        std::string err;
        const int done = lobeExplorerHarness(c, a.frame, r, err);
        if (!err.empty())
            fail("lobex: " + err);
        return done ? Status::Done : Status::Pending;
    }();
    if (n == "viewer") return SAT_OWN
    {
        auto onOff =[&](const char *key, bool &v) {
            if (!c.has(key))
                return;
            const std::string s = lower(c.str(key));
            if (s != "on" && s != "off")
                fail(std::string("viewer: ") + key + "=on|off");
            v = s == "on";
        };
        if (c.has("aim"))
        {
            const std::string a = lower(c.str("aim"));
            if (a == "free")
                viewerAim = 0;
            else if (a == "observer" || a == "from")
                viewerAim = 1;
            else if (a == "toward")
                viewerAim = 2;
            else if (a == "sun")
            {
                // Harness only: a free camera on the Sun's side of the satellite (the backscatter
                // direction) — where a Sun-facing array's own glint is, whatever the observer sees. The
                // same yaw/pitch frame recordModelViewer's presets use (ECEF, the satellite's east/north/up).
                if (viewerSatIndex < 0 || viewerSatIndex >= (int)satOrbits.size())
                    fail("viewer aim=sun: open the viewer on a satellite first (`ui open viewer`)");
                const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
                const double th = earthRotationAngle(t), ct = std::cos(th), st = std::sin(th);
                auto toEcef = [&](glm::dvec3 v) { return glm::dvec3(ct * v.x + st * v.y, -st * v.x + ct * v.y, v.z); };
                const glm::dvec3 P = toEcef(satOrbitStateAt(orbitElemsOf(satOrbits[viewerSatIndex]), t).posEci);
                const glm::dvec3 up = glm::normalize(P);
                glm::dvec3 east = glm::cross(glm::dvec3(0.0, 0.0, 1.0), up);
                east = glm::length(east) > 1e-9 ? glm::normalize(east) : glm::dvec3(1.0, 0.0, 0.0);
                const glm::dvec3 north = glm::cross(up, east);
                const glm::dvec3 d = glm::normalize(toEcef(glm::dvec3(sunDirECI)));
                viewerAim = 0;
                viewerPitchDeg = (float)glm::degrees(std::asin(glm::clamp(glm::dot(d, up), -1.0, 1.0)));
                viewerYawDeg = (float)glm::degrees(std::atan2(glm::dot(d, north), glm::dot(d, east)));
            }
            else
                fail("viewer: aim=free|observer|toward|sun");
        }
        if (c.has("light"))
        {
            const std::string l = lower(c.str("light"));
            if (l != "live" && l != "studio")
                fail("viewer: light=live|studio");
            viewerStudioLight = l == "studio";
        }
        onOff("glare", viewerGlare);
        onOff("shadows", viewerShadows);
        if (c.has("dist"))
        {
            const SatMeshRenderer::TypeMesh *tm = meshRenderer.typeMesh(viewerType);
            if (!tm)
                fail("viewer dist=: open the viewer on a model satellite first (`ui open viewer`)");
            viewerDist = (float)(parseNum(c.str("dist"), "viewer dist") * std::max(0.1f, tm->boundsRadius));
        }
        if (c.has("check")) // the PHOTOMETRY CHECK's Run check (render vs lobes); its result shows a few frames later
            viewerCheckRequested = true;
        updateViewerObserverInfo();
        r["check"] = {{"render", viewerCheckValue[0]}, {"model", viewerCheckValue[1]},
                      {"difference", viewerCheckValue[2]}, {"note", viewerCheckNote}};
        r["aim"] = viewerAim;
        r["studio_light"] = viewerStudioLight;
        r["glare"] = viewerGlare;
        r["flare_per_i"] = viewerFlarePerI;
        r["glints_last_frame"] = meshRenderer.viewerGlintCount(); // the previous frame's list
        r["sat"] = viewerSatIndex;
        nlohmann::json phot = nlohmann::json::array();
        for (int i = 0; i < kViewerPhotRows; ++i)
            phot.push_back(std::string(kViewerPhotLabels[i]) + ": " + viewerPhotValue[i]);
        r["photometry"] = phot;
        r["message"] = std::string("viewer aim=") + (viewerAim == 1 ? "observer" : viewerAim == 2 ? "toward" : "free") +
                       (viewerGlare ? " glare=on" : " glare=off");
        return Status::Done;
    }();
    if (n == "track") return SAT_OWN
    {
        const std::string arg = lower(pos(0));
        bool want = trackActive;
        if (arg == "on" || arg == "true" || arg == "1")
            want = true;
        else if (arg == "off" || arg == "false" || arg == "0")
            want = false;
        else if (!arg.empty())
            fail("track: on|off");
        if (want)
        {
            if ((selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size()) && selectedMoonBase < 0 && !selectedMoon)
                fail("track: select a satellite (`select sat <i>` / `select const <name>`), a Moon-base glint or the Moon first");
            startTrack();
        }
        else
            stopTrack();
        // The camera's own aim beside the satellite's (selection.az_deg/el_deg): while tracking they
        // converge, which is exactly what a test asserts.
        r["track"] = trackActive;
        r["sat"] = selectedSatIndex;
        r["camera_az_deg"] = camera.azDeg;
        r["camera_el_deg"] = camera.elDeg;
        r["selection"] = harnessStateJson()["selection"];
        r["message"] = trackActive ? "track on" : "track off";
        return Status::Done;
    }();
    if (n == "pad") return SAT_OWN
    {
        // A gamepad button press as pollGamepad handles it (no controller needed): the context meaning
        // first (selection focus / A / B), else the button's binding. Marks the pad as
        // the last input, so the HUD shows its focus ring and hints.
        static const std::pair<const char *, int> kButtons[] = {
            {"a", GLFW_GAMEPAD_BUTTON_A}, {"b", GLFW_GAMEPAD_BUTTON_B}, {"x", GLFW_GAMEPAD_BUTTON_X},
            {"y", GLFW_GAMEPAD_BUTTON_Y}, {"lb", GLFW_GAMEPAD_BUTTON_LEFT_BUMPER}, {"rb", GLFW_GAMEPAD_BUTTON_RIGHT_BUMPER},
            {"view", GLFW_GAMEPAD_BUTTON_BACK}, {"back", GLFW_GAMEPAD_BUTTON_BACK}, {"start", GLFW_GAMEPAD_BUTTON_START},
            {"ls", GLFW_GAMEPAD_BUTTON_LEFT_THUMB}, {"rs", GLFW_GAMEPAD_BUTTON_RIGHT_THUMB},
            {"up", GLFW_GAMEPAD_BUTTON_DPAD_UP}, {"down", GLFW_GAMEPAD_BUTTON_DPAD_DOWN},
            {"left", GLFW_GAMEPAD_BUTTON_DPAD_LEFT}, {"right", GLFW_GAMEPAD_BUTTON_DPAD_RIGHT}};
        const std::string name = lower(pos(0));
        int b = -1;
        for (const auto &e : kButtons)
            if (name == e.first)
                b = e.second;
        if (b < 0)
            fail("pad: a|b|x|y|lb|rb|view|start|ls|rs|up|down|left|right");
        lastInputWasGamepad = true;
        // (2026-11-18) The virtual cursor (Start) with no pad connected: pollGamepad returns before it keeps
        // vCursorActive, so this command keeps it as pollGamepad would (toggled and the UI shown; first shown at the
        // window centre). A with the cursor up clicks where it points, as App's lmb: pollGamepad's vCursorClick, held
        // for one frame (KB_SELECT_SAT is skipped, as pollGamepad skips it). `x= y=`: the cursor moves there first.
        const bool emuCursor = gamepadId < 0;
        auto emuCursorSync = [&]()
        {
            if (!emuCursor)
                return;
            vCursorActive = vCursorToggled && uiVisible;
            if (vCursorActive && (vCursorX < 0.0f || c.has("x") || c.has("y")))
            {
                int ww = 0, wh = 0;
                if (win)
                    glfwGetWindowSize(win, &ww, &wh);
                vCursorX = (float)c.num("x", vCursorX < 0.0f ? ww * 0.5 : (double)vCursorX);
                vCursorY = (float)c.num("y", vCursorY < 0.0f ? wh * 0.5 : (double)vCursorY);
            }
        };
        auto cursorJson = [&]() { return nlohmann::json{{"active", vCursorActive}, {"x", vCursorX}, {"y", vCursorY}}; };
        if (b == GLFW_GAMEPAD_BUTTON_A && emuCursor && vCursorToggled && uiVisible)
        {
            if (a.frame == 0)
            {
                emuCursorSync();
                a.scratch["sel0"] = selectedSatIndex;
                vCursorClick = true; // App reads it as the left button on the next frame
                return Status::Pending;
            }
            if (a.frame == 1)
            {
                vCursorClick = false;
                return Status::Pending;
            }
            r["button"] = name;
            r["action"] = "cursor click";
            r["cursor"] = cursorJson();
            r["selected_before"] = a.scratch["sel0"];
            r["selection"] = selectedSatIndex;
            r["message"] = "pad a -> cursor click at " + std::to_string((int)vCursorX) + ", " + std::to_string((int)vCursorY);
            return Status::Done;
        }
        bool used = padContextButton(b, vCursorToggled && uiVisible);
        std::string fired = used ? "context" : "";
        if (!used)
            for (size_t i = 0; i < keybindings.size(); ++i)
                if (!keybindings[i].held && keybindings[i].gpButton == b)
                {
                    dispatchKeyAction((int)i, true);
                    fired = keybindings[i].action;
                }
        emuCursorSync();
        r["button"] = name;
        r["action"] = fired;
        r["pad_focus"] = padFocus;
        r["cursor"] = cursorJson();
        r["selection"] = selectedSatIndex;
        r["message"] = "pad " + name + " -> " + (fired.empty() ? std::string("nothing") : fired);
        return Status::Done;
    }();
    if (n == "bookmark" || n == "bookmarks") return SAT_OWN
    {
        // bookmark add [name] [id=] [scale=] [paused=] | go <n> | update <n> | rename <n> <name> | delete <n> | restore | list
        // The Bookmarks window's actions (SatelliteSimBookmarks.cpp). A thumbnail is captured on a later frame:
        // `wait 3` after add / update before looking at the window.
        if (!bookmarksLoaded_)
            bookmarksLoad();
        const std::string sub = lower(pos(0));
        auto idxArg = [&]() -> int
        {
            const int i = (int)parseNum(pos(1), "bookmark index") - 1;
            if (i < 0 || i >= (int)bookmarks_.size())
                fail("bookmark: no bookmark " + pos(1) + " (" + std::to_string(bookmarks_.size()) + " saved)");
            return i;
        };
        std::string msg;
        if (sub == "add")
        {
            std::string name;
            for (size_t k = 1; !pos(k).empty(); ++k)
                name += (name.empty() ? "" : " ") + pos(k);
            // id= replaces a bookmark with that id (a rerun of the defaults recipe over seeded defaults)
            if (!c.str("id", "").empty())
                for (int k = 0; k < (int)bookmarks_.size(); ++k)
                    if (bookmarks_[k].id == c.str("id", ""))
                    {
                        bookmarkDelete(k);
                        break;
                    }
            const int i = bookmarkAdd(name);
            if (i < 0)
                fail("bookmark add: " + bmStatus_);
            // id= fixes the id (the shipped defaults: tools/harness/scripts/default_bookmarks.satcmd); the
            // thumbnail request follows it. scale= / paused= store the optional look (the clock a Go sets).
            const std::string want = c.str("id", "");
            if (!want.empty())
            {
                if (bmPendingThumb_ == bookmarks_[i].id)
                    bmPendingThumb_ = want;
                bookmarks_[i].id = want;
            }
            if (c.has("scale"))
                bookmarks_[i].lookTimeScaleIdx = (int)c.num("scale", 0.0);
            if (c.has("paused"))
                bookmarks_[i].lookPaused = c.str("paused", "0") != "0" ? 1 : 0;
            bookmarksSave();
            msg = "added " + std::to_string(i + 1) + ": " + bookmarks_[i].name;
        }
        else if (sub == "go")
        {
            const int i = idxArg();
            if (const char *why = tierNeedReason(defaultBookmarkNeeds(bookmarks_[i].id)))
                fail(std::string("bookmark go: ") + why); // as the window's disabled Go
            bookmarkGo(i);
            msg = "went to " + std::to_string(i + 1) + ": " + bookmarks_[i].name;
        }
        else if (sub == "update")
        {
            const int i = idxArg();
            bookmarkUpdate(i);
            msg = "updated " + std::to_string(i + 1);
        }
        else if (sub == "rename")
        {
            const int i = idxArg();
            std::string name;
            for (size_t k = 2; !pos(k).empty(); ++k)
                name += (name.empty() ? "" : " ") + pos(k);
            bookmarks_[i].name = name;
            bookmarksSave();
            msg = "renamed " + std::to_string(i + 1) + ": " + name;
        }
        else if (sub == "delete")
        {
            const int i = idxArg();
            bookmarkDelete(i);
            msg = "deleted " + std::to_string(i + 1);
        }
        else if (sub == "restore")
        {
            const int k = bookmarkRestoreDefaults();
            msg = "restored " + std::to_string(k) + " default bookmarks";
        }
        else if (!sub.empty() && sub != "list")
            fail("bookmark: add [name] [id=] [scale=] [paused=] | go <n> | update <n> | rename <n> <name> | delete <n> | restore | list");
        json list = json::array();
        for (const Bookmark &b : bookmarks_)
            list.push_back({{"name", b.name}, {"id", b.id}, {"when", b.meta[0]}, {"where", b.meta[1]}, {"thumbnail", b.slot >= 0}});
        r["bookmarks"] = list;
        r["thumbnail_pending"] = !bmPendingThumb_.empty() || !bmCaptureFor_.empty();
        r["message"] = msg.empty() ? std::to_string(bookmarks_.size()) + " bookmarks" : msg;
        return Status::Done;
    }();
    if (n == "kessler") return SAT_OWN
    {
        // kessler [state] | breakup <sat> [kind=explosion|asat] | collide <a> <b> | wait [days=<d>] [done]
        // (2026-10-16, "The Sun's Fury"; SatelliteSimKessler.cpp).
        const std::string sub = lower(pos(0));
        if (sub == "breakup" || sub == "collide")
        {
            // "sel" = the selected satellite (2026-10-20, QA: with nothing selected it broke up satellite 0).
            if (lower(pos(1)) == "sel" && (selectedSatIndex < 0 || selectedSatIndex >= (int)satOrbits.size()))
                fail("kessler " + sub + " sel: nothing selected");
            const uint32_t a0 = lower(pos(1)) == "sel" ? (uint32_t)std::max(selectedSatIndex, 0)
                                                        : (uint32_t)parseNum(pos(1), "kessler sat");
            uint8_t kind = kessler::EV_EXPLOSION;
            uint32_t b0 = 0xFFFFFFFFu;
            if (sub == "collide")
            {
                kind = kessler::EV_COLLISION;
                b0 = (uint32_t)parseNum(pos(2), "kessler collide b");
            }
            else if (lower(c.str("kind", "explosion")) == "asat")
                kind = kessler::EV_ASAT;
            std::string why;
            kForceRebuildOnce = c.num("rebuild", 0.0) > 0.5; // the old path: rebuild the history (comparison)
            if (!kesslerUserEvent(kind, a0, b0, &why))
                fail("kessler " + sub + ": " + why);
            r["breakup_ms"] = kLastBreakupMs;
            r["in_place"] = kLastBreakupFast;
            r["frontier_days"] = (kFrontier - kesslerEpoch()) / 86400.0;
        }
        else if (sub == "poscheck")
        {
            // kessler poscheck [n=6] [ev=]: for the latest n breakups that made records (or event ev), the recorded
            // place (Event::pos, ECI) against its parent and its pieces, at the event and now (2026-10-24: the
            // tracker's Watch found a breakup's place ~8100 km from its debris).
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const int want = (int)c.num("n", 6.0);
            std::vector<uint32_t> evs;
            if (c.has("ev"))
                evs.push_back((uint32_t)c.num("ev", 0.0));
            else
                for (size_t i = kEvents.size(); i-- > 0 && (int)evs.size() < want;)
                {
                    const kessler::Event &e = kEvents[i];
                    if (e.t > tNow || e.nRec == 0) continue;
                    if (e.kind != kessler::EV_COLLISION && e.kind != kessler::EV_EXPLOSION && e.kind != kessler::EV_ASAT) continue;
                    // (2026-12-11) pair=1: catastrophic pair collisions only (vmax= m/s: no faster); kind=explosion: explosions only
                    if (c.num("pair", 0.0) > 0.0 &&
                        (e.kind != kessler::EV_COLLISION || !e.catastrophic || e.b == kessler::kSmallRef || e.b == kessler::kNoRef ||
                         (c.has("vmax") && (double)e.vRel > c.num("vmax", 0.0))))
                        continue;
                    if (lower(c.str("kind", "")) == "explosion" && e.kind != kessler::EV_EXPLOSION) continue;
                    evs.push_back((uint32_t)i);
                }
            auto two = [](const kessler::Event &e, double t) {
                kessler::State s0{{e.pos[0], e.pos[1], e.pos[2]}, {e.vel[0], e.vel[1], e.vel[2]}};
                kessler::Elems el = kessler::elemsFromState(s0);
                el.M += std::sqrt(kessler::kGM / (el.a * el.a * el.a)) * (t - e.t);
                return kessler::stateFromElems(el).r;
            };
            nlohmann::json arr = nlohmann::json::array();
            for (uint32_t ev : evs)
            {
                if (ev >= kEvents.size()) continue;
                const kessler::Event &e = kEvents[ev];
                const glm::dvec3 B(e.pos[0], e.pos[1], e.pos[2]);
                nlohmann::json o;
                o["ev"] = ev;
                o["kind"] = (int)e.kind;
                o["origin"] = (int)e.origin;
                o["age_s"] = tNow - e.t;
                o["n_rec"] = e.nRec;
                o["pos_alt_km"] = (glm::length(B) - 6371000.0) / 1000.0;
                // parent a (roster) at the event time
                if (!(e.a & 0x80000000u) && e.a < activeSatCount)
                {
                    const glm::dvec3 P = satOrbitStateAt(orbitElemsAt(satOrbits[e.a], e.t), e.t).posEci;
                    o["parent_a_km_at_t"] = glm::length(P - B) / 1000.0;
                }
                if (!(e.b & 0x80000000u) && e.b < activeSatCount)
                {
                    const glm::dvec3 P = satOrbitStateAt(orbitElemsAt(satOrbits[e.b], e.t), e.t).posEci;
                    o["parent_b_km_at_t"] = glm::length(P - B) / 1000.0;
                }
                const glm::dvec3 Dn = two(e, tNow);
                std::vector<double> dT, dN, dDust, ballDeath;
                int found = 0;
                for (size_t j = 0; j < kPool.size(); ++j)
                {
                    if (kPool[j].event != ev) continue;
                    ++found;
                    // (2026-11-04, issue_20261104_015233) Ballistic pieces (perigee <= 120 km): s from the event to
                    // their death (the re-entry where their arc reaches 100 km), from their birth second.
                    if (kPool[j].a * (1.0 - kPool[j].e) - 6371000.0 <= 120000.0 && kPool[j].deathSec != kessler::kNever)
                        ballDeath.push_back((double)kPool[j].deathSec - (double)kPool[j].bornSec);
                    const SatOrbitElems pe = kessler::poolOrbitElems(kPool[j], (uint32_t)j);
                    dT.push_back(glm::length(satOrbitStateAt(pe, e.t).posEci - B) / 1000.0);
                    const glm::dvec3 Pn = satOrbitStateAt(pe, tNow).posEci;
                    dN.push_back(glm::length(Pn - Dn) / 1000.0);
                    if (found >= 400) break;
                }
                auto med = [](std::vector<double> v) {
                    if (v.empty()) return -1.0;
                    std::sort(v.begin(), v.end());
                    return v[v.size() / 2];
                };
                auto mn = [](const std::vector<double> &v) { return v.empty() ? -1.0 : *std::min_element(v.begin(), v.end()); };
                o["pieces_found"] = found;
                std::sort(ballDeath.begin(), ballDeath.end());
                o["ballistic_pieces"] = (int)ballDeath.size();
                o["ballistic_death_after_s"] = ballDeath;
                o["piece_km_at_t_median"] = med(dT);
                o["piece_km_at_t_min"] = mn(dT);
                o["piece_vs_dust_now_km_median"] = med(dN);
                o["piece_vs_dust_now_km_min"] = mn(dN);
                // (2026-11-03, issue_20261030_180204) Momentum: the pieces' velocity now relative to the target's own
                // orbit (where it would be had it not been hit), mass-weighted and by count, against the pair's
                // centre-of-mass velocity relative to it (mP / (mT + mP) x the carried relative velocity), in the
                // target's (radial, along, normal) frame now; by side (a piece's parent).
                KCollVis cv;
                if (e.kind == kessler::EV_COLLISION && kesslerCollPair(ev, e, cv))
                {
                    const SatOrbitState aN = satOrbitStateAt(orbitElemsOf(satOrbits[cv.tgt]), tNow);
                    const glm::dvec3 R = glm::normalize(aN.posEci);
                    glm::dvec3 Nn = glm::cross(aN.posEci, aN.velEci);
                    Nn = glm::normalize(Nn);
                    const glm::dvec3 Al = glm::cross(Nn, R);
                    auto rtn = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, R), glm::dot(v, Al), glm::dot(v, Nn)); };
                    const glm::dvec3 pred = (cv.mP / (cv.mT + cv.mP)) * cv.vrelL;
                    glm::dvec3 sumMV(0.0), sumV(0.0), sumMVs[2] = {glm::dvec3(0.0), glm::dvec3(0.0)};
                    double sumM = 0.0, sumMs[2] = {0.0, 0.0};
                    int cnt = 0, cntS[2] = {0, 0};
                    const uint32_t refT = cv.tgt >= poolIdx0() ? ((cv.tgt - poolIdx0()) | kessler::kPoolBit) : cv.tgt;
                    for (size_t j = 0; j < kPool.size(); ++j)
                    {
                        if (kPool[j].event != ev) continue;
                        const SatOrbitElems pe = kessler::poolOrbitElems(kPool[j], (uint32_t)j);
                        const glm::dvec3 dv = rtn(satOrbitStateAt(pe, tNow).velEci - aN.velEci);
                        const double m = std::max((double)kPool[j].massKg * (double)kPool[j].weight, 1e-6);
                        const int side = kPool[j].parent == refT ? 0 : 1;
                        sumMV += m * dv;
                        sumM += m;
                        sumV += dv;
                        ++cnt;
                        sumMVs[side] += m * dv;
                        sumMs[side] += m;
                        ++cntS[side];
                    }
                    auto v3 = [](const glm::dvec3 &v) { return nlohmann::json{v.x, v.y, v.z}; };
                    nlohmann::json mo;
                    mo["target_kg"] = cv.mT;
                    mo["projectile_kg"] = cv.mP;
                    mo["vrel_mps"] = cv.vrel;
                    mo["vrel_rtn"] = v3(cv.vrelL);
                    mo["pred_com_dv_rtn"] = v3(pred);
                    mo["pred_com_dv_mps"] = glm::length(pred);
                    if (cnt > 0 && sumM > 0.0)
                    {
                        const glm::dvec3 mw = sumMV / sumM, cw = sumV / (double)cnt;
                        const glm::dvec3 ph = glm::length(pred) > 1e-6 ? pred / glm::length(pred) : glm::dvec3(0.0);
                        mo["pieces"] = cnt;
                        mo["pieces_by_side"] = {cntS[0], cntS[1]};
                        mo["mass_kg_by_side"] = {sumMs[0], sumMs[1]};
                        mo["centroid_dv_rtn_massw"] = v3(mw);
                        mo["centroid_dv_rtn_count"] = v3(cw);
                        mo["centroid_dv_mps_massw"] = glm::length(mw);
                        mo["ratio_along_pred_massw"] = glm::length(pred) > 1e-6 ? glm::dot(mw, ph) / glm::length(pred) : 0.0;
                        mo["ratio_along_pred_count"] = glm::length(pred) > 1e-6 ? glm::dot(cw, ph) / glm::length(pred) : 0.0;
                        mo["perp_mps_massw"] = glm::length(mw - glm::dot(mw, ph) * ph);
                        for (int s = 0; s < 2; ++s)
                            if (sumMs[s] > 0.0)
                                mo[s == 0 ? "side_target_dv_rtn" : "side_projectile_dv_rtn"] = v3(sumMVs[s] / sumMs[s]);
                    }
                    o["momentum"] = mo;
                    // (2026-12-11, issue_20261211_185501 "the dust leaves in a different direction than the debris") The
                    // three axes, ECI: the pair's relative velocity from the parents' own state vectors; the principal
                    // axis of the pieces DRAWN now (born, not held) about their centroid; the major axis of the dust as
                    // uploaded this frame (kDustAxisDbg; absent when the cloud is not drawn). Each one's angle to vrel,
                    // and each projected to the screen (deg, 0 = right, 90 = down; mod 180) through its own centre and,
                    // for vrel, through each of the two centres.
                    nlohmann::json ax;
                    const glm::dvec3 uV = glm::length(cv.vrelEci) > 1e-6 ? glm::normalize(cv.vrelEci) : glm::dvec3(0.0);
                    ax["vrel_eci_unit"] = v3(uV);
                    ax["sample_dt_s"] = (double)e.sampleDt;
                    if (!cv.grid && cv.prj < satOrbits.size() && cv.tgt < satOrbits.size())
                    {
                        // the raw ECI difference of the parents' velocities at the engine's sample time (the projectile
                        // is elsewhere: informative only; vrel above is vrelL carried by the target's frame to the impact)
                        // (two crossing clusters: both are there at the impact itself)
                        const double ts = cv.real ? e.t : e.t - (double)e.sampleDt;
                        const glm::dvec3 vr = satOrbitStateAt(orbitElemsAt(satOrbits[cv.prj], ts), ts).velEci -
                                              satOrbitStateAt(orbitElemsAt(satOrbits[cv.tgt], ts), ts).velEci;
                        if (glm::length(vr) > 1e-6)
                            ax["vrel_raw_vs_vrel_deg"] = glm::degrees(std::acos(std::min(std::abs(glm::dot(glm::normalize(vr), uV)), 1.0)));
                    }
                    const glm::dvec3 eye(obsECI), exE(eci2enuX), eyE(eci2enuY), ezE(eci2enuZ);
                    auto scr = [&](const glm::dvec3 &P, float &sx, float &sy) {
                        const glm::dvec3 rel = P - eye;
                        const glm::vec3 dE = glm::normalize(glm::vec3(glm::dot(rel, exE), glm::dot(rel, eyE), glm::dot(rel, ezE)));
                        return ctx_ && projectSkyDirToScreen(dE, (float)ctx_->swapExtent.width, (float)ctx_->swapExtent.height, sx, sy);
                    };
                    auto scrDeg = [&](const glm::dvec3 &C, const glm::dvec3 &u, double L) -> nlohmann::json {
                        L = std::min(L, 0.3 * glm::length(C - eye));
                        float x0, y0, x1, y1;
                        if (!scr(C - L * u, x0, y0) || !scr(C + L * u, x1, y1))
                            return nullptr;
                        double d = glm::degrees(std::atan2((double)(y1 - y0), (double)(x1 - x0)));
                        d = std::fmod(d + 360.0, 180.0);
                        return nlohmann::json{{"deg", d}, {"len_px", std::hypot(x1 - x0, y1 - y0)}, {"from_px", {x0, y0}}, {"to_px", {x1, y1}}};
                    };
                    auto angTo = [&](const glm::dvec3 &a) {
                        return glm::degrees(std::acos(std::min(std::abs(glm::dot(a, uV)), 1.0)));
                    };
                    {
                        const int32_t nowS = (int32_t)std::floor(tNow - kesslerEpoch());
                        std::vector<glm::dvec3> P;
                        for (size_t j = 0; j < kPool.size(); ++j)
                            if (kPool[j].event == ev && kPoolGen[j] != UINT32_MAX &&
                                !(j < kPoolHidden.size() && kPoolHidden[j]) && kPool[j].bornSec <= nowS)
                                P.push_back(satOrbitStateAt(kessler::poolOrbitElems(kPool[j], (uint32_t)j), tNow).posEci);
                        ax["pieces_drawn"] = P.size();
                        if (P.size() >= 3)
                        {
                            glm::dvec3 mu(0.0);
                            for (const glm::dvec3 &p : P)
                                mu += p;
                            mu /= (double)P.size();
                            glm::dmat3 Cv(0.0);
                            for (const glm::dvec3 &p : P)
                                Cv += glm::outerProduct(p - mu, p - mu);
                            Cv /= (double)P.size();
                            double lam[3];
                            glm::dvec3 vec[3];
                            sym3Principal(Cv, lam, vec);
                            const double L = std::sqrt(std::max(lam[0], 0.0));
                            ax["pieces_axis_eci"] = v3(vec[0]);
                            ax["pieces_sigma_km"] = {L / 1000.0, std::sqrt(std::max(lam[1], 0.0)) / 1000.0, std::sqrt(std::max(lam[2], 0.0)) / 1000.0};
                            ax["pieces_vs_vrel_deg"] = angTo(vec[0]);
                            ax["pieces_screen"] = scrDeg(mu, vec[0], L);
                            ax["vrel_screen_at_pieces"] = scrDeg(mu, uV, L);
                            ax["pieces_centroid_range_km"] = glm::length(mu - eye) / 1000.0;
                        }
                    }
                    for (size_t q = 0; q < kDustDbg.size() && q < kDustAxisDbg.size(); ++q)
                        if ((uint32_t)kDustDbg[q][0] == ev && kDustAxisDbg[q].sigma > 0.0)
                        {
                            const KDustAxis &d = kDustAxisDbg[q];
                            ax["dust_axis_eci"] = v3(d.major);
                            ax["dust_sigma_km"] = d.sigma / 1000.0;
                            ax["dust_vs_vrel_deg"] = angTo(d.major);
                            ax["dust_screen"] = scrDeg(d.ctr, d.major, d.sigma);
                            ax["vrel_screen_at_dust"] = scrDeg(d.ctr, uV, d.sigma);
                            ax["dust_centroid_range_km"] = glm::length(d.ctr - eye) / 1000.0;
                            break;
                        }
                    if (ax.contains("pieces_axis_eci") && ax.contains("dust_axis_eci"))
                    {
                        const glm::dvec3 a(ax["pieces_axis_eci"][0].get<double>(), ax["pieces_axis_eci"][1].get<double>(), ax["pieces_axis_eci"][2].get<double>());
                        const glm::dvec3 b(ax["dust_axis_eci"][0].get<double>(), ax["dust_axis_eci"][1].get<double>(), ax["dust_axis_eci"][2].get<double>());
                        ax["dust_vs_pieces_deg"] = glm::degrees(std::acos(std::min(std::abs(glm::dot(a, b)), 1.0)));
                        if (ax["pieces_screen"].is_object() && ax["dust_screen"].is_object())
                        {
                            const double dd = std::abs(ax["pieces_screen"]["deg"].get<double>() - ax["dust_screen"]["deg"].get<double>());
                            ax["dust_vs_pieces_screen_deg"] = std::min(dd, 180.0 - dd);
                        }
                    }
                    o["axes"] = ax;
                }
                arr.push_back(o);
            }
            r["events"] = arr;
            r["t_now"] = tNow;
        }
        else if (sub == "wait")
        {
            // Until the worker has simulated `days` past the CME (or finished, with `done`).
            const bool all = lower(pos(1)) == "done" || c.has("done");
            const double days = c.num("days", 0.0);
            const double target = all ? 1e18 : kesslerEpoch() + days * 86400.0;
            kesslerWant(target);
            const bool ok = kWorkerDone || (!all && kFrontier >= target);
            // (2026-11-18, h01) What the wait costs: a cache (the shipped prebake, or the user's own) replays its days in
            // a few frames; past it the worker simulates live, ~1 s per day. prebake_hit = the replayed history (the
            // loaded cache, or the events kept across a restart) reaches the request (to an hour). Once the live part has run a few seconds its rate gives an ETA, and a wait that cannot
            // finish in its budget fails now, saying why, instead of sitting out the budget.
            const double now = harness::nowS();
            char hb[24];
            snprintf(hb, sizeof(hb), "%016llx", (unsigned long long)kHash);
            const double replayed = std::max(kCacheFrontier, kReplayUntil);
            const bool hit = !all && replayed + 3600.0 >= target;
            std::string shipped;
            for (const std::string &s : kPrebakeShipped)
                shipped += (shipped.empty() ? "" : ", ") + s;
            if (shipped.empty())
                shipped = "none";
            r["world_hash"] = kHash ? std::string(hb) : std::string();
            r["prebake_hit"] = hit;
            r["prebake_matches"] = kPrebakeMatches;
            r["cache_source"] = kCacheSource;
            r["cache_days"] = kCacheFrontier > kesslerEpoch() ? (kCacheFrontier - kesslerEpoch()) / 86400.0 : 0.0;
            r["replay_days"] = replayed > kesslerEpoch() ? (replayed - kesslerEpoch()) / 86400.0 : 0.0;
            if (a.frame == 0)
                a.scratch["liveT0"] = -1.0;
            const double fDays = (kFrontier - kesslerEpoch()) / 86400.0;
            if (!ok)
            {
                // The live part: from the first frame the frontier is past the cache (no world being rebuilt).
                const bool live = !kRestartBusy && kHash != 0 && kFrontier > replayed;
                double liveT0 = a.scratch["liveT0"].get<double>();
                if (!live || (liveT0 >= 0.0 && kFrontier < a.scratch["liveF0"].get<double>()))
                    liveT0 = -1.0; // (a restart: measure again)
                else if (liveT0 < 0.0)
                {
                    liveT0 = now;
                    a.scratch["liveF0"] = kFrontier;
                }
                a.scratch["liveT0"] = liveT0;
                char prog[160];
                snprintf(prog, sizeof(prog), "frontier day %.1f of %s%s", fDays,
                         all ? "the end" : std::to_string((int)std::ceil(days)).c_str(),
                         live ? " (computing live)" : (kRestartBusy ? " (building the world)" : " (replaying the cache)"));
                a.scratch["progress"] = prog;
                const double ranS = liveT0 >= 0.0 ? now - liveT0 : 0.0;
                const double gainS = liveT0 >= 0.0 ? kFrontier - a.scratch["liveF0"].get<double>() : 0.0;
                if (!all && ranS >= 4.0 && gainS > 0.0)
                {
                    const double sPerDay = ranS / (gainS / 86400.0);
                    const double eta = (target - kFrontier) / 86400.0 * sPerDay;
                    r["eta_s"] = eta;
                    r["live_s_per_day"] = sPerDay;
                    const double left = a.budgetS > 0.0 ? a.budgetS - (now - a.startWall) : 1e300;
                    if (eta > left)
                    {
                        char m[400];
                        const std::string what =
                            kPrebakeMatches ? "the prebake for world " + std::string(hb) + " reaches day " +
                                                  std::to_string((int)((kPrebakeFrontier - kesslerEpoch()) / 86400.0))
                                            : "no prebake for world " + std::string(hb) + " (shipped: " + shipped + ")";
                        snprintf(m, sizeof(m),
                                 ": computing live at %.2f s/day from day %.1f, %.0f days ~ %.1f min (budget left %.0f s); "
                                 "rebuild with tools/make_kessler_prebake.py or pass maxs=<s> (0 = no limit)",
                                 sPerDay, fDays, (target - kFrontier) / 86400.0, eta / 60.0, left);
                        fail("kessler wait days=" + c.str("days", "?") + ": " + what + m);
                    }
                }
                return Status::Pending;
            }
            r["eta_s"] = 0.0;
            r["wait_s"] = now - a.startWall;
        }
        else if (sub == "reentry")
        {
            // kessler reentry: the next re-entry over a dark sky (the settings' "Watch the next re-entry").
            std::string msg;
            if (!kesslerGoToNextReentry(msg, c.num("watch", 0.0) > 0.5))
                fail("kessler reentry: " + msg);
            r["reentry"] = msg;
        }
        else if (sub == "select" && lower(pos(1)) == "dead")
        {
            // kessler select dead [k=<n>] [formation=1]: the n-th roster satellite dead (tumbling) at the current time
            // (formation=1: only formation members, which drift along-track once dead).
            const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const int32_t sec = (int32_t)std::floor(t - kesslerEpoch());
            uint32_t want = (uint32_t)c.num("k", 0.0), seen = 0;
            const bool formOnly = c.num("formation", 0.0) > 0.5;
            int found = -1;
            for (uint32_t i = 0; i < activeSatCount && 2ull * i + 1 < kRosterWords.size(); ++i)
                if (sec >= kRosterWords[2ull * i] && sec < kRosterWords[2ull * i + 1] &&
                    (!formOnly || satOrbits[i].formation) && seen++ == want)
                {
                    found = (int)i;
                    break;
                }
            if (found < 0)
                fail("kessler select dead: only " + std::to_string(seen) + " dead satellites now");
            selectSatellite(found);
        }
        else if (sub == "select")
        {
            // kessler select [k=<n>]: the n-th record (default 0) of the newest player breakup, once the
            // worker has replayed it (Pending until then).
            const kessler::Event *ev = nullptr;
            kessler::Event evCopy;
            size_t evAt = 0;
            for (size_t e = kEvents.size(); e-- > 0;)
                if (((kEvents.core(e).kc >> 3) & 3u) == kessler::ORIGIN_USER && kEvents[e].pad != kessler::kEvBlast)
                {
                    evCopy = kEvents[e];
                    ev = &evCopy;
                    evAt = e;
                    break;
                }
            if (!ev)
            {
                if (kUserEvents.empty())
                    fail("kessler select: no player breakup yet");
                return Status::Pending;
            }
            const uint32_t k = (uint32_t)c.num("k", 0.0);
            if (k >= ev->nRec)
                fail("kessler select: that breakup made " + std::to_string(ev->nRec) + " records");
            const uint32_t evIdx = (uint32_t)evAt;
            uint32_t seen = 0;
            int found = -1;
            for (uint32_t j = 0; j < (uint32_t)kPool.size(); ++j)
                if (kPool[j].event == evIdx && seen++ == k)
                {
                    found = (int)j;
                    break;
                }
            if (found < 0)
                return Status::Pending; // not mirrored yet
            selectSatellite((int)poolIdx0() + found);
        }
        else if (sub == "savecache")
        {
            // kessler savecache [out=<path>] (2026-10-28): writes the event cache now (as the app does at exit) to the
            // user data folder and, with out=, a copy there (the prebake: tools/make_kessler_prebake.py).
            std::string where;
            const double ms = kesslerSaveCacheNow(c.str("out", ""), where);
            if (ms < 0.0)
                fail("kessler savecache: " + where);
            r["path"] = where;
            r["ms"] = ms;
        }
        else if (sub == "fingerprint")
        {
            // kessler fingerprint (2026-10-28): a hash of what the mirror shows at the current second - every slot's
            // record alive or dead by now (the generation shown), the roster's dead / end seconds up to now, the events
            // up to now - so a history replayed from the shipped prebake can be compared with one sampled live.
            const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const int32_t sec = (int32_t)std::floor(t - kesslerEpoch());
            uint64_t hp = 1469598103934665603ull, hr = hp, he = hp;
            auto mix = [](uint64_t h, const void *p, size_t n) {
                const unsigned char *b = (const unsigned char *)p;
                for (size_t i = 0; i < n; ++i)
                    h = (h ^ b[i]) * 1099511628211ull;
                return h;
            };
            size_t np = 0, nr = 0, ne = 0;
            for (uint32_t j = 0; j < (uint32_t)kPool.size(); ++j)
            {
                const kessler::PoolRec &p = kPool[j];
                if (p.bornSec > sec)
                    continue;
                kessler::PoolRec q = p;
                if (q.deathSec > sec)
                    q.deathSec = kessler::kNever; // a death still to come is not part of "now"
                if (q.decaySec > sec)
                    q.decaySec = kessler::kNever;
                hp = mix(hp, &j, 4);
                hp = mix(hp, &q.M0, offsetof(kessler::PoolRec, event) - offsetof(kessler::PoolRec, M0));
                ++np;
            }
            for (size_t i = 0; i + 1 < kRosterWords.size(); i += 2)
            {
                const int32_t d = kRosterWords[i] <= sec ? kRosterWords[i] : kessler::kNever;
                const int32_t e = kRosterWords[i + 1] <= sec ? kRosterWords[i + 1] : kessler::kNever;
                if (d == kessler::kNever && e == kessler::kNever)
                    continue;
                const uint32_t s = (uint32_t)(i / 2);
                hr = mix(hr, &s, 4);
                hr = mix(hr, &d, 4);
                hr = mix(hr, &e, 4);
                ++nr;
            }
            // What each one's orbit does (kessler::RosterLaw), as far as it has begun by now.
            uint64_t hl = 1469598103934665603ull;
            for (uint32_t i = 0; i < (uint32_t)kRosterLaw.size(); ++i)
            {
                kessler::RosterLaw w = kRosterLaw[i];
                const uint32_t now = (uint32_t)std::clamp((double)sec / kessler::kManStepS, 0.0, 65534.0);
                if ((w.man0 & 0xFFFFu) > now)
                    w.man0 |= 0xFFFFu, w.man1 &= 0xFFFF0000u;
                if ((w.man0 >> 16) > now)
                    w.man0 |= 0xFFFF0000u, w.man1 &= 0xFFFFu;
                const bool dead = kRosterWords[2ull * i] <= sec;
                if (w.man0 == 0xFFFFFFFFu && !dead)
                    continue;
                if (!dead)
                    w.kick = 0.0f, w.drag = 0; // (set for a death still to come)
                hl = mix(hl, &i, 4);
                hl = mix(hl, &w, sizeof(w));
            }
            for (size_t i = 0; i < kEvents.size(); ++i)
            {
                const kessler::Event &e = kEvents[i];
                if (e.t > t)
                    continue;
                he = mix(he, &e.t, 8);
                he = mix(he, &e.a, 8);
                he = mix(he, &e.kind, 2);
                he = mix(he, &e.seed, 4);
                he = mix(he, &e.nRec, 4);
                ++ne;
            }
            char b[64];
            snprintf(b, sizeof(b), "%016llx", (unsigned long long)hp);
            r["pool_hash"] = b;
            snprintf(b, sizeof(b), "%016llx", (unsigned long long)hr);
            r["roster_hash"] = b;
            snprintf(b, sizeof(b), "%016llx", (unsigned long long)hl);
            r["law_hash"] = b;
            snprintf(b, sizeof(b), "%016llx", (unsigned long long)he);
            r["event_hash"] = b;
            r["pool_records"] = np;
            r["roster_changed"] = nr;
            r["events"] = ne;
            r["day"] = (t - kesslerEpoch()) / 86400.0;
            r["frontier_days"] = (kFrontier - kesslerEpoch()) / 86400.0;
        }
        else if (sub == "prebake")
        {
            // kessler prebake [require=1] (2026-11-18, h01): the staleness check. Pending until the world is built (its
            // hash known), then this world's hash against the prebakes shipped next to the exe; require=1 fails unless
            // one is this world's (tools/harness/selftest.py runs it at the built-in defaults: a code or data change that
            // moved the hash fails there, not 16 minutes into a script).
            if (kHash == 0 || !kPrebakeChecked || kRestartBusy)
            {
                kesslerWant(kesslerEpoch() + 1.0); // (a phone builds the world when it is needed)
                a.scratch["progress"] = "the world is being built";
                return Status::Pending;
            }
            char hb[24];
            snprintf(hb, sizeof(hb), "%016llx", (unsigned long long)kHash);
            std::string shipped;
            for (const std::string &s : kPrebakeShipped)
                shipped += (shipped.empty() ? "" : ", ") + s;
            r["world_hash"] = std::string(hb);
            r["prebake_shipped"] = kPrebakeShipped;
            r["prebake_matches"] = kPrebakeMatches;
            r["prebake_days"] = kPrebakeMatches ? (kPrebakeFrontier - kesslerEpoch()) / 86400.0 : 0.0;
            if (c.flag("require", false) && !kPrebakeMatches)
                fail("kessler prebake: STALE - no shipped prebake for world " + std::string(hb) + " (kessler_prebake/: " +
                     (shipped.empty() ? std::string("none") : shipped) +
                     "); at the built-in defaults rebuild it: python tools/make_kessler_prebake.py");
            r["message"] = kPrebakeMatches ? "prebake " + std::string(hb) + " matches (" +
                                                 std::to_string((int)r["prebake_days"].get<double>()) + " days)"
                                           : "no prebake for world " + std::string(hb) + " (shipped: " +
                                                 (shipped.empty() ? std::string("none") : shipped) + ")";
            return Status::Done;
        }
        else if (sub == "crossings")
        {
            // kessler crossings [hours=24] [n=20] [mates=0] (2026-12-30): the collisions of two clusters whose planes cross in
            // the next hours, as they will be drawn: how far the two orbits miss at the impact, how far one cluster is moved
            // along its track for it, who still flies with each of the two (mates= at least that many with either), and the
            // mates the fragments reach.
            const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const double tEnd = t + std::min(c.num("hours", 24.0), 25.0) * 3600.0;
            const size_t nMax = (size_t)c.num("n", 20.0);
            const int mates = (int)c.num("mates", 0.0);
            nlohmann::json arr = nlohmann::json::array();
            size_t all = 0;
            double worst = 0.0;
            for (size_t k = kEvents.lowerBound(t - 6.0 * 3600.0, [](const kessler::Event &e, double x) { return e.t < x; }); k < kEvents.size(); ++k)
            {
                if (!kEvents.src->spilled(k))
                    continue;
                const kessler::Event &e = kEvents.src->spill(k);
                if (e.t > tEnd + 6.0 * 3600.0)
                    break;
                if (e.pad != kessler::kEvCross || e.t <= t || e.t > tEnd)
                    continue;
                KClusterInfo ca, cb;
                KCollVis cv;
                if (!kesslerClusterInfo(e.a, e.t - 1.0, ca) || !kesslerClusterInfo(e.b, e.t - 1.0, cb) || !kesslerCollPair(k, e, cv))
                    continue;
                ++all;
                worst = std::max(worst, cv.missM);
                if (std::max(ca.mates, cb.mates) < mates || arr.size() >= nMax)
                    continue;
                nlohmann::json hits = nlohmann::json::array();
                int further = 0;
                for (size_t q = k + 1; q < kEvents.size() && q < k + 20000; ++q)
                {
                    if (!kEvents.src->spilled(q))
                        continue;
                    const kessler::Event &h = kEvents.src->spill(q);
                    if (h.pad != kessler::kEvChain || h.t > e.t + 1000.0 || h.t < e.t - 130.0)
                        continue;
                    const auto same = [&](uint32_t x, uint32_t y) {
                        if (x >= activeSatCount || y >= activeSatCount || satOrbits[x].constIdx != satOrbits[y].constIdx)
                            return false;
                        const ConstellationConfig &cc = constellations[satOrbits[x].constIdx];
                        const uint32_t C = (uint32_t)std::max(cc.clusterSize, 1);
                        return (x - cc.orbitStart) / C == (y - cc.orbitStart) / C;
                    };
                    if (h.b != kessler::kSmallRef)
                        further += same(h.a, e.a) && same(h.b, e.b);
                    else if (same(h.a, e.a) || same(h.a, e.b))
                        hits.push_back({{"sat", h.a}, {"after_s", h.t - e.t}, {"vrel_mps", h.vRel}, {"broke_up", (bool)h.catastrophic}});
                }
                arr.push_back({{"ev", k}, {"in_s", e.t - t}, {"utc_j2000", e.t}, {"a", e.a}, {"b", e.b}, {"miss_m", cv.missM},
                               {"vrel_mps", cv.vrel}, {"moved_km", (double)e.sampleDt * glm::two_pi<double>() * satOrbits[e.b].R_sat / 1000.0},
                               {"a_mates", ca.mates}, {"b_mates", cb.mates}, {"a_left", ca.left}, {"b_left", cb.left},
                               {"alt_km", (glm::length(cv.pos) - 6371000.0) / 1000.0}, {"further_pairs", further}, {"mates_hit", hits}});
            }
            r["crossings"] = arr;
            r["count"] = all;
            r["miss_max_m"] = worst;
        }
        else if (sub == "mem")
            r["mem"] = kesslerMemJson();
        else if (!sub.empty() && sub != "state")
            fail("kessler: state | breakup <sat> [kind=explosion|asat] | collide <a> <b> | wait [days=] [done] [maxs=] | select [k=] | fingerprint | crossings [hours=24] [n=20] [mates=] | prebake [require=1] | savecache [out=] | mem");
        r["kessler"] = kesslerStateJson();
        const nlohmann::json &kj = r["kessler"];
        char msg[200];
        snprintf(msg, sizeof(msg), "frontier day %.1f%s, %zu events, %zu records; now: %d dead, %d fragments",
                 kj["frontier_days"].get<double>(), kWorkerDone ? " (done)" : "", kEvents.size(), kPool.size(),
                 kj["now"]["dead_satellites"].get<int>(), kj["now"]["fragments"].get<int>());
        r["message"] = msg;
        return Status::Done;
    }();

    if (n == "missions") return SAT_OWN
    {
        // missions [state] | go <index|twilight|crew|fury|fury_night> [watch=1] | launch <index|twilight|crew|fury> | catch |
        // tab upcoming|ongoing|kessler
        // (2026-10-19, SatelliteSimMissions.cpp): the Missions window's rows and actions.
        const std::string sub = lower(pos(0));
        if (sub.empty() || sub == "state")
        {
            r["missions"] = missionsStateJson();
            return Status::Done;
        }
        if (sub == "go")
        {
            std::string msg;
            if (!missionsGo(lower(pos(1)), c.num("watch", 0.0) > 0.5, msg))
                fail("missions go: " + msg);
            msStatus = msg;
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "launch")
        {
            // missions launch <index|twilight|crew|fury> (2026-10-24): the Upcoming rows' / the Sun's Fury's Watch (the
            // launch under way, its stage tracked once listed; the storm night).
            std::string msg;
            if (!missionsWatch(lower(pos(1)), msg))
                fail("missions launch: " + msg);
            msStatus = msg;
            r["message"] = msg;
            r["sunlit_from_s"] = launchWatchLitT;
            r["scan_samples"] = launchWatchScanN;
            return Status::Done;
        }
        if (sub == "catch")
        {
            // missions catch: Settings > Launches "Watch a Starship catch" (the landing burn, the ship tracked).
            std::string msg;
            if (!launchWatchCatch(msg))
                fail("missions catch: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "ongoing")
        {
            // missions ongoing <row> [go=1]: an Ongoing row's Select (go=1: its Go to); rows are state's `ongoing`.
            std::string msg;
            missionsRefresh(true);
            if (!missionsOngoingAct((int)parseNum(pos(1), "missions ongoing"), c.num("go", 0.0) > 0.5, msg))
                fail("missions ongoing: " + msg);
            msStatus = msg;
            r["message"] = msg;
            r["selected"] = selectedSatIndex;
            return Status::Done;
        }
        if (sub == "milestone" || sub == "milestones")
        {
            // missions milestone [list|next|prev|<index>] [row=<ongoing row>] (2026-10-20): the mission timeline of
            // Go to's object, else the selection's (row=: an Ongoing launch row's); next / prev / an index skip to just
            // before that milestone at 1x, keeping the selection / Go to on the object.
            const std::string what = lower(pos(1).empty() ? std::string("list") : pos(1));
            const bool isList = what == "list" || what == "state";
            int dir = 0, index = -1;
            if (what == "next")
                dir = 1;
            else if (what == "prev" || what == "previous")
                dir = -1;
            else if (!isList)
                index = (int)parseNum(what, "missions milestone");
            std::string msg;
            MissionSubject s;
            if (c.has("row"))
            {
                missionsRefresh(true);
                const int row = (int)c.num("row", 0);
                if (row < 0 || row >= (int)msOngoing.size() || (msOngoing[(size_t)row].cat != 0 && msOngoing[(size_t)row].cat != 2))
                    fail("missions milestone: row " + std::to_string(row) + " is not a launch in flight (see `missions` ongoing)");
                if (!isList && !missionsMilestone(row, dir, index, msg))
                    fail("missions milestone: " + msg);
                missionSubjectOfBatch(msOngoing[(size_t)row].key, s, kMsPayload);
            }
            else
            {
                if (!missionSubjectNow(s))
                    fail("missions milestone: the selection / Go to's object has no mission timeline");
                if (!isList)
                {
                    if (!missionJump(s, dir, index, msg))
                        fail("missions milestone: " + msg);
                    missionSubjectNow(s);
                }
            }
            r["mission"] = missionSubjectJson(s);
            r["message"] = isList ? s.title : msg;
            return Status::Done;
        }
        if (sub == "watch")
        {
            // The Kessler tracker's k-th latest breakup (0 = the newest): its Watch button.
            kesslerStateCached();
            const int k = std::atoi(pos(1).c_str());
            // (2026-12-11) ev=<i>: the Watch of event i of the log (kessler poscheck's `ev`), listed or not
            if (!c.has("ev") && (k < 0 || k >= kCountsLive.nRecent))
            {
                fail("missions watch: no such breakup (the tracker lists " + std::to_string(kCountsLive.nRecent) +
                     "; open it and wait for the counts)");
            }
            std::string msg;
            if (!kesslerWatchEvent(c.has("ev") ? (uint32_t)c.num("ev", 0.0) : kCountsLive.recent[k], msg))
                fail("missions watch: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "tab")
        {
            const std::string t = lower(pos(1));
            msTab = t == "ongoing" ? 1 : (t == "kessler" || t == "tracker" || t == "controls") ? 2
                  : (t == "reflectors" || t == "reflector" || t == "sites") ? 3
                  : (t == "mitigation" || t == "lab" || t == "starmind") ? 4 : 0;
            msChrome.open = true;
            uiVisible = true;
            return Status::Done;
        }
        if (sub == "mitigation" || sub == "lab")
        {
            if (c.has("focus"))
            {
                const std::string f = lower(c.str("focus"));
                mitLabFocus = (f == "reflect" || f == "reflector" || f == "1") ? 1 : 0;
            }
            if (c.has("open") && c.flag("open", true))
            {
                msTab = 4;
                msChrome.open = true;
                uiVisible = true;
            }
            satStatsWant(4);
            reflectorCensusWant(4);
            if (a.frame < (phoneRest() ? 30 : 4))
                return Status::Pending;
            r["mitigation"] = mitigationLabJson();
            return Status::Done;
        }
        if (sub == "reflectors" || sub == "sites")
        {
            // missions reflectors [row=<i>] (2026-11-24, SatelliteSimReflectorSites.cpp): the Reflectors tab's rows from
            // a census run for this command (waits for it: two frames or so); row= also clicks that row's Watch.
            if (a.frame == 0)
                a.scratch["gen"] = rsGen;
            reflectorCensusWant(4);
            if (rsGen == a.scratch["gen"].get<uint64_t>() && a.frame < 120)
                return Status::Pending;
            r["reflectors"] = reflectorSitesJson();
            if (c.has("row"))
            {
                const int row = (int)c.num("row", 0.0);
                if (row < 0 || row >= (int)rsRows.size())
                    fail("missions reflectors: row " + std::to_string(row) + " of " + std::to_string(rsRows.size()));
                std::string msg;
                if (!reflectorSiteWatch(rsRows[(size_t)row].site, msg))
                    fail("missions reflectors: " + msg);
                msStatus = msg;
                r["message"] = msg;
                r["lat_deg"] = obsLatDeg;
                r["lon_deg"] = obsLonDeg;
                r["az_deg"] = camera.azDeg;
                r["el_deg"] = camera.elDeg;
                return Status::Done;
            }
            r["message"] = std::to_string(rsRows.size()) + " sites lit, " + std::to_string(rsLit) + " of " +
                           std::to_string(rsMirrors) + " mirrors";
            return Status::Done;
        }
        fail("missions: state | go <index|twilight|crew|fury|fury_night> [watch=1] | ongoing <row> [go=1] | "
             "milestone [list|next|prev|<i>] [row=<ongoing row>] | reflectors [row=<i>] | "
             "tab upcoming|ongoing|kessler|reflectors");
    }();
    if (n == "deploy") return SAT_OWN
    {
        // deploy [state] | stats [from=YYYY-MM-DD] [to=YYYY-MM-DD] [step=30] (2026-10-20, the deployment era).
        const std::string sub = lower(pos(0));
        if (sub == "stats")
        {
            const double from = launch::dateToJ2000(c.str("from", "2026-10-20"));
            const double to = launch::dateToJ2000(c.str("to", "2040-12-08"));
            if (std::isnan(from) || std::isnan(to) || to <= from)
                fail("deploy stats: from= / to= as YYYY-MM-DD, from < to");
            r["stats"] = deployStatsJson(from, to, c.num("step", 30.0));
            r["message"] = "peak " + r["stats"].value("peak_launches_per_day", nlohmann::json(0)).dump() + " launches a day";
            return Status::Done;
        }
        r["deploy"] = deployStateJson();
        r["message"] = std::to_string(r["deploy"].value("roster_there", 0ull)) + " of " +
                       std::to_string(r["deploy"].value("roster_total", 0ull)) + " roster satellites there";
        return Status::Done;
    }();
    if (n == "joints") return SAT_OWN
    {
        // joints [sat=<i>] [minutes=200] [step=20] (2026-10-20, issue 20261020_214656): each child group's joint angle
        // (its rotation relative to its parent) over time for a roster satellite (default: the selection), by the CPU
        // pose evaluator the meshes use; max_step_deg is the largest change between samples (a joint flip shows as
        // ~180 degrees, a continuous joint as ~360 / its period x step).
        const int si = c.has("sat") ? (int)c.num("sat", -1.0) : selectedSatIndex;
        if (si < 0 || si >= (int)activeSatCount)
            fail("joints: select a roster satellite (or sat=<i>)");
        const SatelliteType &type = satTypes[satOrbits[(size_t)si].typeIdx];
        if (type.groups.size() < 2)
            fail("joints: this type has no child groups");
        const SatOrbitElems e = rosterElemsOf(satOrbits[(size_t)si]);
        const double t0 = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const double stepS = std::max(1.0, c.num("step", 20.0));
        const int nS = (int)std::clamp(c.num("minutes", 200.0) * 60.0 / stepS, 2.0, 20000.0);
        std::vector<double> maxStep(type.groups.size(), 0.0), atMax(type.groups.size(), 0.0);
        std::vector<glm::dmat3> prev(type.groups.size());
        json series = json::array();
        for (int k = 0; k <= nS; ++k)
        {
            const double t = t0 + stepS * k;
            const SatOrbitState st = satOrbitStateAt(e, t);
            AttGeometry geo;
            geo.nadir = st.nadir;
            geo.velocity = st.velocity;
            geo.radiusM = glm::length(st.posEci);
            geo.sun = sunDirEciAt(t);
            geo.siteIdeal = geo.nadir;
            geo.tumbleAngle = st.tumbleAngle;
            geo.tumbleAxis = e.tumbleAxis;
            const std::vector<GroupPose> poses = evalGroupPoses(type.groups, geo, false);
            json row = json::array();
            for (size_t g = 1; g < type.groups.size(); ++g)
            {
                const int par = type.groups[g].parent < 0 ? 0 : type.groups[g].parent;
                const glm::dmat3 rel = glm::transpose(poses[(size_t)par].R) * poses[g].R;
                if (k > 0)
                {
                    const glm::dmat3 d = glm::transpose(prev[g]) * rel;
                    const double ang = glm::degrees(std::acos(std::clamp((d[0][0] + d[1][1] + d[2][2] - 1.0) * 0.5, -1.0, 1.0)));
                    if (ang > maxStep[g])
                    {
                        maxStep[g] = ang;
                        atMax[g] = t - t0;
                    }
                }
                prev[g] = rel;
                const double ang0 = glm::degrees(std::acos(std::clamp((rel[0][0] + rel[1][1] + rel[2][2] - 1.0) * 0.5, -1.0, 1.0)));
                row.push_back(std::round(ang0 * 10.0) / 10.0);
            }
            if (k % std::max(1, nS / 40) == 0)
                series.push_back(row);
        }
        json gj = json::array();
        std::string m;
        for (size_t g = 1; g < type.groups.size(); ++g)
        {
            gj.push_back({{"group", type.groups[g].name}, {"mode", jointModeName(type.groups[g].jointMode)},
                          {"max_step_deg", maxStep[g]}, {"at_s", atMax[g]}});
            char b[96];
            snprintf(b, sizeof(b), "%s%s max step %.2f deg", m.empty() ? "" : ", ", type.groups[g].name.c_str(), maxStep[g]);
            m += b;
        }
        r["groups"] = gj;
        r["angle_series_deg"] = series;
        r["message"] = type.name + ": " + m;
        return Status::Done;
    }();

    if (n == "launch") return SAT_OWN
    {
        // launch [state] | list [hours=48] | next [twilight=0|1] (2026-10-18, SatelliteSimLaunches.cpp).
        const std::string sub = lower(pos(0));
        if (sub == "padstats")
        {
            r["padstats"] = launchPadStatsJson(c.num("hours", 168.0));
            r["message"] = std::to_string(r["padstats"].value("same_pad_pairs_within_90min", 0)) +
                           " same-pad pairs within 90 min";
            return Status::Done;
        }
        if (sub == "wait")
        {
            // launch wait [maxs=30]: until every batch around the clock is built and moved in (after a jump of the clock the
            // background job takes seconds, however few or many frames those are) and every satellite up has its record on the
            // GPU (1200 a frame). Fails at maxs.
            if (a.frame == 0)
                a.scratch["t0"] = harness::nowS();
            const double took = harness::nowS() - a.scratch["t0"].get<double>();
            if (a.frame < 3 || !launchesSettled() || launchRecordsDue()) // (3: the jump's own walk has run)
            {
                if (took > c.num("maxs", 30.0))
                    fail("launch wait: after " + std::to_string((int)took) + " s " + (launchesSettled() ? std::to_string(launchRecordsDue()) + " records are not written yet" : "the batches are still being built"));
                return Status::Pending;
            }
            r["seconds"] = took;
            r["frames"] = a.frame;
            r["message"] = "launches built";
            return Status::Done;
        }
        if (sub == "list")
        {
            const nlohmann::json l = launchListJson(c.num("hours", 48.0));
            r["launches"] = l;
            r["message"] = std::to_string(l.size()) + " launches";
            return Status::Done;
        }
        if (sub == "range")
        {
            // (2026-12-21) the schedule with the ground tracks, for tools/range_safety.py
            const std::string name = safeName(c.str("file", "range"));
            const nlohmann::json l = launchRangeJson(c.num("hours", 168.0), c.num("tracks", 1.0) > 0.5, c.str("vehicle", ""));
            const std::string path = harnessRunner_->runDir() + "/captures/" + name + ".json";
            std::error_code ec;
            std::filesystem::create_directories(harnessRunner_->runDir() + "/captures", ec);
            std::ofstream(path) << l.dump();
            r["path"] = path;
            r["launches"] = l.size();
            r["message"] = std::to_string(l.size()) + " launches -> " + path;
            return Status::Done;
        }
        if (sub == "why")
        {
            r["why"] = launchWhyJson(c.num("hours", 720.0));
            return Status::Done;
        }
        if (sub == "next")
        {
            std::string msg;
            const std::string when = lower(c.str("when", c.num("twilight", 0.0) > 0.5 ? "twilight" : "any"));
            if (!launchGoToNextWhen(msg, when == "twilight" ? 1 : when == "day" ? 2 : when == "night" ? 3 : 0,
                                    c.str("vehicle", ""), c.num("pad_dist_m", 0.0), c.num("lead", 30.0),
                                    c.num("side", 1.0)))
                fail("launch next: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "ship")
        {
            std::string msg;
            launchShipDay_ = c.num("day", 0.0) > 0.5;
            const bool okS = launchGoToShipEntry(msg);
            launchShipDay_ = false;
            if (!okS)
                fail("launch ship: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "ships")
        {
            r["ships"] = launchShipsJson();
            r["message"] = std::to_string(r["ships"].size()) + " landing ships at sea";
            return Status::Done;
        }
        if (sub == "droneship")
        {
            // launch droneship [lead=60] [dist_m=1500] [az=60] [h=5] [day=1|night=1] [vehicle=falcon9|new_glenn]: the next
            // booster landing on a ship (2026-10-20): the clock lead s before touchdown at 1x, the observer dist_m from
            // the ship toward az (clockwise from its bow) h m above the sea, looking just above the deck.
            std::string msg;
            const int dn = c.num("day", 0.0) > 0.5 ? 1 : c.num("night", 0.0) > 0.5 ? -1 : 0;
            if (!launchGoToShipLanding(c.num("lead", 60.0), c.num("dist_m", 1500.0), c.num("az", 60.0), c.num("h", 5.0),
                                       dn, c.str("vehicle", ""), msg))
                fail("launch droneship: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "pads")
        {
            r["pads"] = launchPadsJson();
            r["message"] = std::to_string(r["pads"].size()) + " pads";
            return Status::Done;
        }
        if (sub == "pad")
        {
            // launch pad <site id> [dist_m=600] [az=200] [h=2]: the observer at a pad, looking at its tower
            // (az clockwise from the pad's heading).
            std::string msg;
            if (!launchGoToPad(pos(1), c.num("dist_m", 600.0), c.num("az", 200.0), c.num("h", 2.0), msg))
                fail("launch pad: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "landing")
        {
            // launch landing [booster=1] [lead=90] [dist_m=2500] [day=1]: the next tower catch (a ship, or a booster;
            // day=1: with the Sun above 10 deg at the pad).
            std::string msg;
            const bool sea = c.num("droneship", 0.0) > 0.5; // (2026-10-20) a booster's landing at sea
            const bool bst = c.num("booster", 0.0) > 0.5 || sea;
            if (!launchGoToLanding(sea ? 2 : bst ? 1 : 0, c.num("lead", bst ? 60.0 : 90.0), c.num("dist_m", 2500.0), msg,
                                   c.num("day", 0.0) > 0.5))
                fail("launch landing: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "vent")
        {
            std::string msg;
            if (!launchGoToVent(msg))
                fail("launch vent: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "deorbit" || sub == "deploy" || sub == "fairing")
        {
            // (2026-10-19) the next sunlit upper stage as it turns for its deorbit burn / 10 s before it deploys /
            // (2026-10-20) 10 s before its fairing separates, the observer 250 km aside (then `launch select
            // kind=upper` and `follow`).
            std::string msg;
            if (!launchGoToStageEvent(msg, sub == "deorbit" ? 2 : sub == "deploy" ? 3 : 4, c.str("filter", ""),
                                      (int)c.num("min_members", 0.0)))
                fail("launch " + sub + ": " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "crew")
        {
            // launch crew [station=ISS] [event=dock] [lead=60] [follow=1] (2026-10-20): the next crew flight event at a
            // station, its spacecraft selected (and followed). Events: launch sep phasing arrive axis hold400 hold200
            // hold20 dock undock depart deorbit entry chutes splash.
            std::string msg;
            // (2026-10-21) craft=progress|tianzhou|cargo dragon|cargo|crew: the visiting vehicle's kind; event=abort:
            // the moment the station's loss called its flight off.
            if (!launchGoToCrew(c.str("station", ""), c.str("event", "dock"), c.num("lead", 60.0),
                                c.num("follow", 1.0) > 0.5, msg, c.str("craft", "")))
                fail("launch crew: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "reentry")
        {
            std::string msg;
            if (!launchGoToNextReentry(msg, c.num("watch", 0.0) > 0.5))
                fail("launch reentry: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "select")
        {
            std::string msg;
            const std::string kind = lower(c.str("kind", "train"));
            // Drawn objects (this frame's heads): rocket stages, the ship coming home, re-entry fireballs.
            static const std::pair<const char *, int> kTr[] = {{"rocket", 1}, {"booster", 11}, {"upper", 12},
                                                               {"ship", 2}, {"fireball", 0},
                                                               {"retiree_reentry", 3}, {"stage_reentry", 4},
                                                               {"kessler_reentry", 5}, {"fragment", 6}, {"fairing", 7},
                                                               {"crew", 8}};
            int trKind = -1;
            for (const auto &k : kTr)
                if (kind == k.first)
                    trKind = k.second;
            if (trKind >= 0)
            {
                // (2026-10-20) Right after a jump (`launch next`, a Missions Go) the framed launch's stages are listed
                // a frame or more later: wait up to 30 frames for them rather than take another launch's rocket.
                if ((trKind == 1 || trKind > 10) && launchFocusKey != 0 && !launchFocusListed() && a.frame < 30)
                    return Status::Pending;
                if (!selectTransient(trKind > 10 ? 1 : trKind, msg, trKind > 10 ? trKind - 11 : -1,
                                     c.num("nearest", 0.0) > 0.5))
                    fail("launch select: " + msg);
            }
            else if (!launchSelect(kind == "retiree" ? 1 : 0, msg, (int)c.num("member", -1.0), c.num("easing", 0.0) > 0.5))
                fail("launch select: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "legacy")
        {
            // (2026-10-19) write the launch records the pre-fix way (diagnostics: an in-app before / after of the jitter)
            launchLegacyRecords(lower(pos(1)) == "on");
            r["message"] = std::string("legacy launch records ") + (lower(pos(1)) == "on" ? "on" : "off");
            return Status::Done;
        }
        if (sub == "exact")
        {
            // (2026-10-26) the CPU's launch-record elements exact at the current sim time (meshes, follow, readouts),
            // or the written Kepler record as before (A/B of issue 20261026_205544)
            launchExactElems(lower(pos(1)) != "off");
            r["message"] = std::string("exact launch elements ") + (lower(pos(1)) != "off" ? "on" : "off");
            return Status::Done;
        }
        if (sub == "jitter")
        {
            r["jitter"] = launchJitterJson((int)c.num("batches", 6.0));
            r["message"] = r["jitter"].dump();
            return Status::Done;
        }
        if (sub == "trace")
        {
            // launch trace [from=YYYY-MM-DD[THH:MM]] [days=400] [vehicle=<id>] [program=<name part>] [key=<batch>]
            // (2026-10-20, tools/harness/mission_ops.py): the next launch of every (vehicle, program) pair after `from`
            // (default: now), traced through its phases from the launch model; key= traces one batch.
            if (c.has("key"))
            {
                r["trace"] = launchTraceBatchJson(std::stoull(c.str("key", "0")));
                r["message"] = r["trace"].value("vehicle", std::string("?"));
                return Status::Done;
            }
            double from = (double)simDayJ2000 * 86400.0 + simSecInDay;
            if (c.has("from"))
            {
                from = launch::dateToJ2000(c.str("from", ""));
                if (std::isnan(from))
                    fail("launch trace: from= as YYYY-MM-DD[THH:MM]");
            }
            r["trace"] = launchTraceJson(from, c.num("days", 400.0), c.str("vehicle", ""), c.str("program", ""),
                                         c.num("phases", 1.0) > 0.5);
            int nf = 0;
            for (const auto &x : r["trace"].value("combos", nlohmann::json::array()))
                nf += x.value("found", false);
            r["message"] = std::to_string(nf) + " of " + std::to_string(r["trace"].value("combos", nlohmann::json::array()).size()) +
                           " vehicle / program pairs found";
            return Status::Done;
        }
        if (sub == "formation")
        {
            // launch formation key=<batch> [samples=8]: a formation train's arrangement from release to arrival.
            r["formation"] = launchFormationJson(std::stoull(c.str("key", "0")), (int)c.num("samples", 8.0), c.num("before", 0.0) > 0.5);
            r["message"] = r["formation"].value("constellation", std::string("?"));
            return Status::Done;
        }
        if (sub == "goto")
        {
            // launch goto key=<batch> [t=<s after lift-off>] [ground=0|1]: the clock at that moment of that launch (1x,
            // running); ground=1 also puts the observer beside the pad. Then `launch select kind=...` takes its stages.
            std::string msg;
            if (!launchGoToKey(std::stoull(c.str("key", "0")), c.num("ground", 0.0) > 0.5, -c.num("t", 0.0), msg))
                fail("launch goto: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "check")
        {
            r["check"] = launchCheckJson();
            r["message"] = r["check"].dump();
            return Status::Done;
        }
        if (sub == "look")
        {
            std::string msg;
            if (!launchLook((int)c.num("stage", 1.0), msg))
                fail("launch look: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (!sub.empty() && sub != "state")
            fail("launch: state | list [hours=48] | next [twilight=0|1] | look [stage=0|1] | pads | pad <site> | landing [booster=1]");
        r["launches"] = launchStateJson();
        r["message"] = r["launches"].dump();
        return Status::Done;
    }();

    if (n == "roster") return SAT_OWN
    {
        // roster list | remove "<name>" | add "<name>" (2026-10-15): change the roster at runtime. Removed
        // constellations stay available to add back (same satellites: each keeps its random stream).
        const std::string sub = lower(pos(0));
        if (sub == "remove" || sub == "add")
        {
            if (!ctx_)
                fail("roster: no device");
            const std::string name = pos(1);
            if (sub == "remove" && !rosterRemove(*ctx_, name))
                fail("roster remove: no constellation '" + name + "' in the roster (see `roster list`)");
            std::string why;
            if (sub == "add" && !rosterAdd(*ctx_, name, &why))
                fail("roster add: " + why);
        }
        else if (sub == "set")
        {
            // roster set <id>|main (2026-11-30): switch to another roster set in one rebuild.
            if (!ctx_)
                fail("roster: no device");
            std::string id = pos(1);
            if (lower(id) == "main" || lower(id) == "real")
                id.clear();
            std::string why;
            const auto t0 = std::chrono::steady_clock::now();
            if (!rosterSet(*ctx_, id, &why))
                fail("roster set: " + why);
            r["rebuild_ms"] = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        }
        else if (!sub.empty() && sub != "list" && sub != "sets")
            fail("roster: list | sets | set <id>|main | remove <name> | add <name>");
        json in = json::array(), out = json::array();
        for (const auto &cc : constellations)
            in.push_back({{"name", cc.name}, {"count", cc.orbitCount}, {"first", cc.orbitStart}});
        for (const auto &d : constellationDefs)
        {
            bool present = d.set != activeSet_ && !d.everySet; // (another set's entry: not this roster's to add)
            for (const auto &cc : constellations)
                present = present || cc.name == d.name;
            if (!present)
                out.push_back(d.name);
        }
        json sets = json::array();
        for (const RosterSetInfo &s : rosterSets_)
            sets.push_back({{"id", s.id.empty() ? std::string("main") : s.id}, {"label", s.label},
                            {"satellites", s.satellites}, {"active", s.id == activeSet_}});
        r["sets"] = sets;
        r["set"] = activeSet_.empty() ? std::string("main") : activeSet_;
        r["roster"] = in;
        r["available"] = out;
        r["satellites"] = activeSatCount;
        r["message"] = std::to_string(constellations.size()) + " constellations, " + std::to_string(activeSatCount) +
                       " satellites, " + std::to_string(out.size()) + " removed";
        return Status::Done;
    }();

    if (n == "orbits") return SAT_OWN
    {
        // orbits [state] | <name>|all on|off | terminator|equator on|off | alt <km> | width <px> | opacity <0..1> |
        // next "<name>" align|extreme (2026-11-30): the orbit lines (SatelliteSimOrbitLines.cpp). `next` moves the
        // clock to the next time the entry's sun-synchronous plane is nearest to / farthest from the terminator.
        const std::string what = pos(0), wl = lower(what), arg = lower(pos(1));
        auto onOff = [&](bool &v) {
            if (arg == "on" || arg == "off")
                v = arg == "on";
            else
                fail("orbits " + wl + ": on|off");
        };
        if (wl.empty() || wl == "state")
        {
        }
        else if (wl == "terminator")
            onOff(orbitShowTerminator);
        else if (wl == "equator")
            onOff(orbitShowEquator);
        else if (wl == "alt")
            orbitReferenceAltKm = std::clamp((float)parseNum(pos(1), "orbits alt"), 0.0f, 40000.0f);
        else if (wl == "width")
            orbitLineWidthPx = std::clamp((float)parseNum(pos(1), "orbits width"), 1.0f, 8.0f);
        else if (wl == "opacity")
            orbitLineOpacity = std::clamp((float)parseNum(pos(1), "orbits opacity"), 0.0f, 1.0f);
        else if (wl == "next")
        {
            const std::string name = pos(1), kind = lower(pos(2));
            if (kind != "align" && kind != "extreme")
                fail("orbits next \"<name>\" align|extreme");
            const ConstellationConfig *cc = nullptr;
            for (const auto &c2 : constellations)
                if (ieq(c2.name, name.c_str()))
                    cc = &c2;
            if (!cc)
                fail("orbits next: no constellation '" + name + "' (see `const list`)");
            const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
            double ang = 0.0;
            const double t = orbitNextTerminatorTurn(*cc, now, kind == "extreme", &ang);
            if (t < 0.0)
                fail("orbits next: '" + name + "' has no sun-synchronous plane");
            const double days = std::floor(t / 86400.0);
            simDayJ2000 = (int64_t)days;
            simSecInDay = t - days * 86400.0;
            r["utc"] = isoFromJ2000(t);
            r["off_terminator_deg"] = ang;
        }
        else
        {
            bool v = false;
            onOff(v);
            int changed = 0;
            for (auto &c2 : constellations)
                if ((wl == "all" || ieq(c2.name, what.c_str())) && (!v || !c2.rings.empty()))
                {
                    c2.orbitLines = v;
                    ++changed;
                }
            if (!changed)
                fail("orbits: no constellation '" + what + "' (see `const list`)");
        }
        r["orbits"] = orbitLinesStateJson();
        int on = 0;
        for (const auto &c2 : constellations)
            on += c2.orbitLines ? 1 : 0;
        r["message"] = std::to_string(on) + " constellation(s) with lines" + (orbitShowTerminator ? ", terminator" : "") +
                       (orbitShowEquator ? ", equator" : "") +
                       (r.contains("utc") ? ", " + r["utc"].get<std::string>() + " " + std::to_string(r["off_terminator_deg"].get<double>()).substr(0, 5) + " deg" : "");
        return Status::Done;
    }();

    if (n == "const") return SAT_OWN
    {
        const std::string name = pos(0);
        if (lower(name) == "list" || name.empty())
        {
            json list = json::array();
            for (const auto &cc : constellations)
                list.push_back({{"name", cc.name}, {"category", constCategoryOf(cc)}, {"enabled", cc.enabled}, {"highlight", cc.highlight},
                                {"count", cc.orbitCount}, {"type", satTypes[cc.typeIdx].name}});
            r["constellations"] = list;
            r["message"] = std::to_string(list.size()) + " constellations";
            return Status::Done;
        }
        const std::string state = lower(pos(1));
        int changed = 0;
        for (auto &cc : constellations)
            if (lower(name) == "all" || ieq(cc.name, name.c_str()))
            {
                if (state == "on" || state == "off")
                    cc.enabled = state == "on";
                else if (!state.empty())
                    fail("const: on|off");
                if (c.has("highlight"))
                    cc.highlight = c.flag("highlight", cc.highlight);
                ++changed;
            }
        if (!changed)
            fail("const: no constellation '" + name + "' (see `const list`)");
        r["message"] = std::to_string(changed) + " constellation(s) updated";
        return Status::Done;
    }();

    // ── settings ────────────────────────────────────────────────────────────────
    if (n == "get") return SAT_OWN
    {
        const json all = buildSettingsJson();
        if (c.pos.empty())
        {
            r["settings"] = all;
            r["message"] = "all settings";
            return Status::Done;
        }
        const json *v = lookupPath(all, pos(0));
        if (!v)
            fail("get: no setting '" + pos(0) + "' (use `get` or `get <section>` to list)");
        r["key"] = pos(0);
        r["value"] = *v;
        r["message"] = pos(0) + " = " + v->dump();
        return Status::Done;
    }();
    if (n == "expect") return SAT_OWN
    {
        // expect <setting path | cine.<path> | state.<path>> <value> [tol=1e-4]: fails the run unless it matches
        // (numbers within tol, anything else as text). cine.<path> reads the open cinematic's JSON (cine.name,
        // cine.shots.0.keys.1.t); state.<path> the `state` command's JSON (state.observer.lat_deg, state.time.utc).
        const std::string path = pos(0);
        const bool isCine = path.rfind("cine.", 0) == 0, isState = path.rfind("state.", 0) == 0;
        const json src = isCine ? cineToJson(cine_) : isState ? harnessStateJson() : buildSettingsJson();
        const json *v = lookupPath(src, isCine ? path.substr(5) : isState ? path.substr(6) : path);
        if (!v)
            fail("expect: no value '" + path + "'");
        const std::string want = pos(1);
        bool ok;
        if (v->is_number())
        {
            char *end = nullptr;
            const double w = std::strtod(want.c_str(), &end);
            ok = end != want.c_str() && std::abs(v->get<double>() - w) <= c.num("tol", 1e-4) * std::max(1.0, std::abs(w));
        }
        else if (v->is_boolean())
            ok = (want == "true" || want == "1" || want == "on") == v->get<bool>();
        else
            ok = (v->is_string() ? v->get<std::string>() : v->dump()) == want;
        r["key"] = path;
        r["value"] = *v;
        if (!ok)
            fail("expect " + path + " = " + want + ", got " + v->dump());
        r["message"] = path + " = " + v->dump() + " (as expected)";
        return Status::Done;
    }();
    if (n == "set") return SAT_OWN
    {
        std::vector<std::pair<std::string, std::string>> pairs;
        for (size_t i = 0; i + 1 < c.pos.size(); i += 2)
            pairs.push_back({c.pos[i], c.pos[i + 1]});
        if (c.pos.size() % 2)
            fail("set: <section.key> <value>");
        for (const auto &kv : c.kv)
            pairs.push_back(kv);
        if (pairs.empty())
            fail("set: <section.key> <value>");
        const json before = buildSettingsJson();
        const float oldRenderScale = renderScale;
        const FpsCapMode oldCap = fpsCapMode;
        std::string msg;
        for (const auto &kv : pairs)
        {
            const json *cur = lookupPath(before, kv.first);
            if (!cur)
                fail("set: no setting '" + kv.first + "' (use `get <section>` to list)");
            json v = parseValue(kv.second);
            if (cur->is_number() && !v.is_number())
                fail("set: " + kv.first + " is a number, got '" + kv.second + "'");
            if (cur->is_boolean() && v.is_string())
            {
                const std::string s = lower(v.get<std::string>());
                if (s == "on" || s == "off")
                    v = s == "on";
            }
            applySettingsJson(patchFor(kv.first, v), true);
            const json after = buildSettingsJson(); // held: lookupPath returns a pointer into it
            const json *now = lookupPath(after, kv.first);
            r[kv.first] = now ? *now : json();
            msg += (msg.empty() ? "" : ", ") + kv.first + " = " + (now ? now->dump() : "?");
        }
        if (ctx_ && fabsf(renderScale - oldRenderScale) > 1e-6f)
        {
            vkDeviceWaitIdle(ctx_->device);
            destroySkyLowResResources(ctx_->device);
            createSkyLowResResources(*ctx_);
        }
        if (fpsCapMode != oldCap)
            applyFpsCapMode();
        r["message"] = msg;
        return Status::Done;
    }();
    if (n == "vram") return SAT_OWN
    {
        // The video-memory readout and the frame-size targets' re-placement (SatelliteSim.h vramScaledPressured_).
        if (c.has("replace")) vramReplace_ = c.num("replace", 1.0) > 0.5;
        if (c.has("margin_mb")) vramMarginMb_ = (float)std::max(0.0, c.num("margin_mb", vramMarginMb_));
        if (ctx_ && c.num("rebuild", 0.0) > 0.5)
            recreateComputeScaledTargetsTracked(*ctx_);
#ifndef __EMSCRIPTEN__
        // hog=<MB>: hold this much video memory at the highest priority, as another app's use of the card does to the budget
        // (hog=0 gives it back). In 128 MB pieces, so the driver can place each.
        if (ctx_ && c.has("hog"))
        {
            static std::vector<VkDeviceMemory> hog;
            for (VkDeviceMemory m : hog) vkFreeMemory(ctx_->device, m, nullptr);
            hog.clear();
            for (int k = 0, nk = std::min((int)c.num("hog", 0.0), 7000) / 128; k < nk; ++k)
            {
                VkMemoryPriorityAllocateInfoEXT pr{VK_STRUCTURE_TYPE_MEMORY_PRIORITY_ALLOCATE_INFO_EXT};
                pr.priority = 1.0f;
                VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, ctx_->pageableMemoryEnabled ? &pr : nullptr};
                mi.allocationSize = 128ull << 20;
                mi.memoryTypeIndex = ctx_->findMemoryType(~0u, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
                VkDeviceMemory m = VK_NULL_HANDLE;
                if (vkAllocateMemory(ctx_->device, &mi, nullptr, &m) != VK_SUCCESS)
                    break;
                hog.push_back(m);
            }
            r["hog_mb"] = hog.size() * 128;
        }
#endif
        const VulkanContext::DeviceLocalBudget b = ctx_ ? ctx_->deviceLocalBudget() : VulkanContext::DeviceLocalBudget{};
        const double MB = 1.0 / (1024.0 * 1024.0);
        r["vram"] = {{"usage_mb", b.usage * MB}, {"budget_mb", b.budget * MB}, {"vma_alloc_mb", b.vmaBytes * MB},
                     {"vma_block_mb", b.vmaBlockBytes * MB}, {"replace", vramReplace_}, {"margin_mb", vramMarginMb_},
                     {"pressured", vramScaledPressured_}, {"pressured_builds", vramPressuredBuilds_},
                     {"scaled_targets_rebuilt", vramScaledRebuilds_}};
#ifndef __EMSCRIPTEN__
        // list=<n>: the largest allocations, those of one name (who made it, its size) as one row [MB, count, name].
        if (const int nl = (int)c.num("list", 0.0); nl > 0 && ctx_)
        {
            char *txt = nullptr;
            vmaBuildStatsString(ctx_->allocator, &txt, VK_TRUE);
            const json all = json::parse(txt ? txt : "{}", nullptr, false);
            vmaFreeStatsString(ctx_->allocator, txt);
            std::map<std::string, std::pair<double, int>> by;
            std::function<void(const json &)> walk = [&](const json &o) {
                if (o.is_object() && o.contains("Size") && o.contains("Type") && o["Type"] != "FREE")
                {
                    auto &e = by[o.contains("Name") ? o["Name"].get<std::string>() : o["Type"].get<std::string>()];
                    e.first += o["Size"].get<double>() * MB;
                    ++e.second;
                }
                else if (o.is_structured())
                    for (const auto &v : o) walk(v);
            };
            walk(all);
            std::vector<std::pair<double, std::string>> v;
            for (const auto &[k, e] : by) v.push_back({e.first, k});
            std::sort(v.rbegin(), v.rend());
            for (int i = 0; i < (int)v.size() && i < nl; ++i)
                r["vram"]["list"].push_back({std::round(v[i].first * 10.0) / 10.0, by[v[i].second].second, v[i].second});
        }
#endif
        char m[160];
        snprintf(m, sizeof(m), "VRAM %.0f / %.0f MB (VMA %.0f)%s", b.usage * MB, b.budget * MB, b.vmaBytes * MB,
                 vramScaledPressured_ ? ", targets built under pressure" : "");
        r["message"] = m;
        return Status::Done;
    }();
    if (n == "preset") return SAT_OWN
    {
        if (phone::active() && ieq(pos(0), "Full")) // (a phone's: Planetarium and its four switches; the other names leave the switches alone)
        {
            phoneSetMode(kPhoneFull);
            r["preset"] = "Full";
            r["knockout_mask"] = debugDisableMask;
            r["message"] = "preset Full: " + phoneProtoOn();
            return Status::Done;
        }
        for (int i = 0; i <= (int)GraphicsPreset::Lite; ++i)
            if (ieq(pos(0), kGraphicsPresetNames[i]))
            {
                applyGraphicsPreset((GraphicsPreset)i);
                r["preset"] = kGraphicsPresetNames[i];
                r["knockout_mask"] = debugDisableMask;
                r["message"] = std::string("preset ") + kGraphicsPresetNames[i];
                return Status::Done;
            }
        fail("preset: Planetarium, Lite, Low, Medium, High, Ultra, Potato (or Custom); on a phone Full too");
    }();
    if (n == "knockout" || n == "ko") return SAT_OWN
    {
        auto bitOf = [&](const std::string &key) -> uint32_t
        {
            if (key == "potato_sky")
                return 262144u;
            if (key == "lite_sky")
                return 524288u;
            for (int i = 0; i < debugToggleTableSize(); ++i)
            {
                uint32_t bit;
                const char *label, *jk;
                if (debugToggleAt(i, bit, label, jk) && (key == jk || key == std::to_string(bit)))
                    return bit;
            }
            fail("knockout: unknown key '" + key + "' (see `knockout list`)");
        };
        if (lower(pos(0)) == "list")
        {
            json list = json::array();
            for (int i = 0; i < debugToggleTableSize(); ++i)
            {
                uint32_t bit;
                const char *label, *jk;
                if (debugToggleAt(i, bit, label, jk))
                    list.push_back({{"key", jk}, {"bit", bit}, {"label", label}, {"on", (debugDisableMask & bit) != 0}});
            }
            list.push_back({{"key", "potato_sky"}, {"bit", 262144}, {"label", "Potato sky shader"}, {"on", (debugDisableMask & 262144u) != 0}});
            list.push_back({{"key", "lite_sky"}, {"bit", 524288}, {"label", "SKY_LITE sky shader"}, {"on", (debugDisableMask & 524288u) != 0}});
            r["knockouts"] = list;
            r["message"] = std::to_string(list.size()) + " knockout bits";
            return Status::Done;
        }
        for (const std::string &tok : c.pos)
        {
            if (tok == "none" || tok == "0")
                debugDisableMask = 0;
            else if (isdigit((unsigned char)tok[0]))
                debugDisableMask = (uint32_t)strtoul(tok.c_str(), nullptr, 0);
            else if (tok[0] == '+')
                debugDisableMask |= bitOf(tok.substr(1));
            else if (tok[0] == '-')
                debugDisableMask &= ~bitOf(tok.substr(1));
            else
                debugDisableMask |= bitOf(tok);
        }
        graphicsPreset = GraphicsPreset::Custom; // what the Display tab does when a box is ticked
        // A knockout changes what is drawn: no temporal history carries the other mask's image (the clouds' history
        // kept cloud drawn into sky that the restored terrain covers: the knockout selftest's ridge outlines).
        skyTaaHistValid = false;
        cv2HistoryValid = false;
        r = harnessStateJson()["render"];
        r["message"] = "mask " + std::to_string(debugDisableMask);
        return Status::Done;
    }();

    // ── UI ──────────────────────────────────────────────────────────────────────
    if (n == "ui") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        auto chromeOf = [&](const std::string &w) -> WindowChrome *
        {
            const std::string l = lower(w);
            if (l == "settings")
                return &settingsChrome;
            if (l == "viewcontrols" || l == "controls")
                return &viewControlsChrome;
            if (l == "trace")
                return &traceChrome;
            if (l == "info")
                return &infoChrome;
            if (l == "viewer" || l == "view")
                return &viewerChrome;
            if (l == "bookmarks" || l == "bookmark")
                return &bmChrome;
            if (l == "reports" || l == "report" || l == "issues")
                return &rpChrome;
            if (l == "cine" || l == "cinematics")
                return &cineChrome;
            if (l == "missions" || l == "mission")
                return &msChrome;
            if (l == "weather")
                return &wxChrome;
            if (l == "skyevents" || l == "sky")
                return &skChrome;
            if (l == "lobes" || l == "lobex")
                return &lexChrome;
            if (l == "satstats" || l == "stats")
                return &satStatsChrome;
            if (l == "photo" || l == "photomode")
                return &photoChrome;
            return nullptr;
        };
        if (sub == "dump")
        {
            // Every drawn rect/text/image with its box, id and text, plus three automatic checks:
            // text cut by its scissor (a clipped label, or a scroll view's edge row), text off the
            // window, and text boxes overlapping each other (two labels drawn on top of each other).
            if (!harnessUi_)
                fail("ui dump: no UI renderer yet");
            if (a.frame == 0)
            {
                harnessUi_->requestLayoutDump();
                return Status::Pending;
            }
            if (!harnessUi_->layoutDumpReady())
            {
                if (a.frame > 30)
                    fail("ui dump: the UI did not record (is a clean capture pending every frame?)");
                return Status::Pending;
            }
            const auto &items = harnessUi_->layoutDump();
            const float px = UIRenderer::layoutScale(); // (phone mode: the layout is in CSS pixels)
            const float W = ctx_ ? (float)ctx_->swapExtent.width / px : 0.0f, H = ctx_ ? (float)ctx_->swapExtent.height / px : 0.0f;
            json list = json::array(), clipped = json::array(), offscreen = json::array(), overlaps = json::array();
            json windows = json::array(), winOff = json::array();
            std::vector<size_t> texts;
            for (size_t i = 0; i < items.size(); ++i)
            {
                const auto &it = items[i];
                json e = {{"i", i}, {"kind", it.kind}, {"box", {it.x, it.y, it.w, it.h}}};
                if (!it.id.empty())
                {
                    e["id"] = it.id;
                    e["index"] = it.idIndex; // CLAY_IDI's index: `GenWin` index = the window id (0 settings, 8 missions...)
                    // (2026-10-21) every window's rect, and whether it lies inside the screen
                    if (it.id == "GenWin" && it.kind == std::string("rect"))
                    {
                        const bool inside = it.x >= -0.5f && it.y >= -0.5f && it.x + it.w <= W + 0.5f && it.y + it.h <= H + 0.5f;
                        windows.push_back({{"win", it.idIndex}, {"box", {it.x, it.y, it.w, it.h}}, {"inside", inside},
                                           {"cover", W > 0 && H > 0 ? it.w * it.h / (W * H) : 0.0f}});
                        if (!inside)
                            winOff.push_back(it.idIndex);
                    }
                }
                if (it.kind == std::string("text"))
                {
                    e["text"] = it.text;
                    e["font"] = it.fontSize;
                    e["clip"] = {it.clip[0], it.clip[1], it.clip[2], it.clip[3]};
                    texts.push_back(i);
                    const float tol = 0.5f;
                    const bool inClip = it.x >= it.clip[0] - tol && it.y >= it.clip[1] - tol &&
                                        it.x + it.w <= it.clip[0] + it.clip[2] + tol &&
                                        it.y + it.h <= it.clip[1] + it.clip[3] + tol;
                    // (text wholly outside its scissor is not drawn: a scroll view's rows below its edge)
                    const bool hidden = it.x >= it.clip[0] + it.clip[2] || it.y >= it.clip[1] + it.clip[3] ||
                                        it.x + it.w <= it.clip[0] || it.y + it.h <= it.clip[1];
                    if (!inClip)
                        clipped.push_back({{"i", i}, {"text", it.text}, {"box", e["box"]}, {"hidden", hidden},
                                           {"clip", {it.clip[0], it.clip[1], it.clip[2], it.clip[3]}}});
                    if (!hidden && (it.x < -tol || it.y < -tol || it.x + it.w > W + tol || it.y + it.h > H + tol))
                        offscreen.push_back({{"i", i}, {"text", it.text}, {"box", e["box"]}});
                }
                list.push_back(e);
            }
            for (size_t p = 0; p < texts.size(); ++p)
                for (size_t q = p + 1; q < texts.size(); ++q)
                {
                    const auto &A = items[texts[p]], &B = items[texts[q]];
                    // Only text under the same scissor: a window floating over the HUD is layering,
                    // not a layout bug.
                    if (A.clip[0] != B.clip[0] || A.clip[1] != B.clip[1] || A.clip[2] != B.clip[2] || A.clip[3] != B.clip[3])
                        continue;
                    const float ox = std::min(A.x + A.w, B.x + B.w) - std::max(A.x, B.x);
                    const float oy = std::min(A.y + A.h, B.y + B.h) - std::max(A.y, B.y);
                    if (ox > 1.0f && oy > 1.0f)
                        overlaps.push_back({{"a", A.text}, {"b", B.text}, {"a_box", {A.x, A.y, A.w, A.h}},
                                            {"b_box", {B.x, B.y, B.w, B.h}}});
                }
            json out = {{"width", W}, {"height", H}, {"ui_scale", uiScale}, {"ui_scale_setting", uiScaleUser}, {"ui_dpi_scale", uiDpiScale}, {"items", list},
                        {"text_clipped", clipped}, {"text_offscreen", offscreen}, {"text_overlaps", overlaps},
                        {"windows", windows}, {"windows_offscreen", winOff}};
            if (phone::active())
            {
                // What a finger can press, less what a scroll view hides of it (tools/harness/ui_phone.py)
                json targets = json::array();
                for (const UIRenderer::DumpTarget &t : harnessUi_->dumpTargets())
                    targets.push_back({{"id", t.id}, {"index", t.index}, {"box", {t.x, t.y, t.w, t.h}}, {"full", {t.fullW, t.fullH}}});
                out["targets"] = targets;
                out["phone"] = phoneState();
            }
            const std::string name = safeName(pos(1).empty() ? "layout" : pos(1));
            const std::string path = harnessRunner_->capturePath(name, ".layout.json");
            std::ofstream(path) << out.dump(1) << '\n';
            r["file"] = path;
            r["items"] = list.size();
            r["text_clipped"] = clipped.size();
            r["text_offscreen"] = offscreen.size();
            r["text_overlaps"] = overlaps.size();
            r["windows"] = windows;
            r["windows_offscreen"] = winOff.size();
            if (!overlaps.empty())
                r["overlaps"] = overlaps;
            r["message"] = name + ".layout.json: " + std::to_string(list.size()) + " items, " +
                           std::to_string(clipped.size()) + " clipped, " + std::to_string(offscreen.size()) +
                           " off-screen, " + std::to_string(overlaps.size()) + " overlapping text";
            return Status::Done;
        }
        if (sub == "scroll")
        {
            // ui scroll <ElementId>[:index] <px>|+<px>: puts a scroll view (last frame's) that far down its content.
            std::string idStr = pos(1);
            int index = -1;
            const size_t colon = idStr.rfind(':');
            if (colon != std::string::npos)
            {
                index = (int)parseNum(idStr.substr(colon + 1), "ui scroll index");
                idStr = idStr.substr(0, colon);
            }
            const Clay_String cs{false, (int32_t)idStr.size(), idStr.c_str()};
            const Clay_ScrollContainerData sd =
                Clay_GetScrollContainerData(index >= 0 ? Clay_GetElementIdWithIndex(cs, (uint32_t)index) : Clay_GetElementId(cs));
            if (idStr.empty() || !sd.found)
                fail("ui scroll <ElementId>[:index] <px>: no scroll view '" + pos(1) + "'");
            const std::string by = pos(2).empty() ? "0" : pos(2);
            const float to = (float)parseNum(by, "ui scroll px") + (by[0] == '+' ? -sd.scrollPosition->y : 0.0f);
            const float room = std::max(0.0f, sd.contentDimensions.height - sd.scrollContainerDimensions.height);
            sd.scrollPosition->y = -std::clamp(to, 0.0f, room);
            r["y"] = -sd.scrollPosition->y;
            r["room"] = room;
            r["message"] = pos(1) + " at " + std::to_string((int)-sd.scrollPosition->y) + " of " + std::to_string((int)room);
            return Status::Done;
        }
        if (sub == "hover")
        {
            // ui hover <ElementId>[:index] [fx=] [fy=] | ui hover off (2026-10-21): the scripted pointer rests over the
            // element (no press) until `ui hover off` or the next `ui click` — tooltips show for a capture.
            if (lower(pos(1)) == "off")
            {
                harnessPtrActive_ = false;
                harnessPtrDown_ = false;
                r["message"] = "pointer released";
                return Status::Done;
            }
            std::string idStr = pos(1);
            int index = -1;
            const size_t colon = idStr.rfind(':');
            if (colon != std::string::npos)
            {
                index = (int)parseNum(idStr.substr(colon + 1), "ui hover index");
                idStr = idStr.substr(0, colon);
            }
            if (idStr.empty())
                fail("ui hover <ElementId>[:index] | off");
            const Clay_String cs{false, (int32_t)idStr.size(), idStr.c_str()};
            const Clay_ElementId eid = index >= 0 ? Clay_GetElementIdWithIndex(cs, (uint32_t)index) : Clay_GetElementId(cs);
            const Clay_ElementData d = Clay_GetElementData(eid);
            if (!d.found)
                fail("ui hover: no element '" + pos(1) + "' in the last frame's layout");
            harnessPtrX_ = d.boundingBox.x + d.boundingBox.width * (float)c.num("fx", 0.5);
            harnessPtrY_ = d.boundingBox.y + d.boundingBox.height * (float)c.num("fy", 0.5);
            harnessPtrActive_ = true;
            harnessPtrDown_ = false;
            r["x"] = harnessPtrX_;
            r["y"] = harnessPtrY_;
            r["message"] = "pointer over " + pos(1);
            return Status::Done;
        }
        if (sub == "click")
        {
            // ui click <ElementId>[:index] [fx=] [fy=] [to_fx= to_fy=] [hold=frames]: the pointer moves onto the element's centre (last frame's
            // layout), presses for a frame, releases. Drives the real input path (hover, click, text-field focus).
            if (a.frame == 0)
            {
                std::string idStr = pos(1);
                int index = -1;
                const size_t colon = idStr.rfind(':');
                if (colon != std::string::npos)
                {
                    index = (int)parseNum(idStr.substr(colon + 1), "ui click index");
                    idStr = idStr.substr(0, colon);
                }
                if (idStr.empty())
                    fail("ui click <ElementId>[:index] (ids as in `ui dump`)");
                const Clay_String cs{false, (int32_t)idStr.size(), idStr.c_str()};
                const Clay_ElementId eid = index >= 0 ? Clay_GetElementIdWithIndex(cs, (uint32_t)index) : Clay_GetElementId(cs);
                const Clay_ElementData d = Clay_GetElementData(eid);
                if (!d.found)
                    fail("ui click: no element '" + pos(1) + "' in the last frame's layout");
                harnessPtrX_ = d.boundingBox.x + d.boundingBox.width * (float)c.num("fx", 0.5);
                harnessPtrY_ = d.boundingBox.y + d.boundingBox.height * (float)c.num("fy", 0.5);
                // to_fx= / to_fy=: a DRAG to that point of the element (the press, then the pointer moves there
                // and holds a few frames before the release).
                a.scratch["tx"] = d.boundingBox.x + d.boundingBox.width * (float)c.num("to_fx", c.num("fx", 0.5));
                a.scratch["ty"] = d.boundingBox.y + d.boundingBox.height * (float)c.num("to_fy", c.num("fy", 0.5));
                if (harnessUi_ && (harnessPtrX_ < 0.0f || harnessPtrY_ < 0.0f || harnessPtrX_ >= harnessUi_->input().screenW ||
                                   harnessPtrY_ >= harnessUi_->input().screenH))
                    fail("ui click: '" + pos(1) + "' is off screen at " + std::to_string((int)harnessPtrX_) + ", " +
                         std::to_string((int)harnessPtrY_) + " (scrolled out of its window?)");
                harnessPtrActive_ = true;
                harnessPtrDown_ = false;
                a.scratch["x"] = harnessPtrX_;
                a.scratch["y"] = harnessPtrY_;
                return Status::Pending; // a frame with the pointer over it (hover), then the press
            }
            if (a.frame == 1)
            {
                harnessPtrDown_ = true;
                return Status::Pending;
            }
            const bool drag = c.has("to_fx") || c.has("to_fy");
            if (drag && harnessPtrDown_)
            {
                harnessPtrX_ = a.scratch["tx"].get<float>();
                harnessPtrY_ = a.scratch["ty"].get<float>();
            }
            if (a.frame < 2 + (int)c.num("hold", drag ? 3.0 : 0.0))
                return Status::Pending;
            if (harnessPtrDown_)
            {
                harnessPtrDown_ = false;
                return Status::Pending; // the release frame
            }
            harnessPtrActive_ = false;
            r["x"] = a.scratch["x"];
            r["y"] = a.scratch["y"];
            r["text_focus"] = textEdit_.id != 0;
            r["message"] = "clicked " + pos(1);
            return Status::Done;
        }
        if (sub == "type")
        {
            // ui type <text>: each character as typed (onChar), into the focused text field or the console.
            std::string t;
            for (size_t i = 1; i < c.pos.size(); ++i)
                t += (i > 1 ? " " : "") + c.pos[i];
            for (char ch : t)
                onChar(win, (unsigned char)ch);
            r["text_focus"] = textEdit_.id != 0;
            r["buffer"] = textEdit_.buf;
            r["message"] = "typed " + std::to_string(t.size()) + " chars";
            return Status::Done;
        }
        if (sub == "key")
        {
            // ui key <enter|esc|tab|backspace|delete|left|right|home|end|ctrl+a|ctrl+v|...>: a key press (onKey).
            const std::string k = lower(pos(1));
            static const std::pair<const char *, int> keys[] = {
                {"enter", GLFW_KEY_ENTER}, {"esc", GLFW_KEY_ESCAPE}, {"escape", GLFW_KEY_ESCAPE}, {"tab", GLFW_KEY_TAB},
                {"backspace", GLFW_KEY_BACKSPACE}, {"delete", GLFW_KEY_DELETE}, {"left", GLFW_KEY_LEFT},
                {"right", GLFW_KEY_RIGHT}, {"home", GLFW_KEY_HOME}, {"end", GLFW_KEY_END}, {"w", GLFW_KEY_W},
                {"up", GLFW_KEY_UP}, {"down", GLFW_KEY_DOWN}, {"space", GLFW_KEY_SPACE}, // (2026-11-16: Pause in the opening)
                // the screenshot / report keys (2026-10-19): f7 new issue shot, f9 shot, f10 screenshot with UI, f12 screenshot
                {"f6", GLFW_KEY_F6}, {"f7", GLFW_KEY_F7}, {"f8", GLFW_KEY_F8}, {"f9", GLFW_KEY_F9}, {"f10", GLFW_KEY_F10}, {"f12", GLFW_KEY_F12},
                // the mission milestone keys (2026-10-20)
                {"]", GLFW_KEY_RIGHT_BRACKET}, {"[", GLFW_KEY_LEFT_BRACKET},
                // the time keys' defaults (2026-11-18: a key changing the rate while an event window is open)
                {".", GLFW_KEY_PERIOD}, {",", GLFW_KEY_COMMA}};
            int code = -1;
            for (const auto &e : keys)
                if (k == e.first)
                    code = e.second;
            if (code < 0 && k.size() == 1 && k[0] >= 'a' && k[0] <= 'z') // any letter (2026-10-28: the selection's I / G / T)
                code = GLFW_KEY_A + (k[0] - 'a');
            if (code < 0)
                fail("ui key: enter | esc | tab | backspace | delete | left | right | up | down | home | end | w | f7 | f8 | f9 | f10 | f12 | ] | [");
            onKey(win, code, GLFW_PRESS);
            onKey(win, code, GLFW_RELEASE);
            r["text_focus"] = textEdit_.id != 0;
            r["buffer"] = textEdit_.buf;
            r["message"] = "key " + k;
            return Status::Done;
        }
        if (sub == "phone")
        {
            std::string msg;
            if (!phoneCommand(lower(pos(1)), msg))
                fail("ui phone: " + msg);
            r["phone"] = phoneState();
            r["message"] = "ui phone " + pos(1) + (msg.empty() ? "" : ": " + msg);
            return Status::Done;
        }
        if (sub == "show" || sub == "hide")
            uiVisible = sub == "show";
        else if (sub == "scale")
        {
            // the SETTING (display.ui_scale); `auto=0|1` the window-height factor (display.ui_auto_scale); `dpi=<x>`
            // pins the monitor's display scaling (uiDpiScale) for reproducible pixel sizes, dpi=0 follows the monitor
            uiScaleUser = glm::clamp((float)parseNum(pos(1), "ui scale"), kUiScaleUserMin, kUiScaleUserMax);
            if (c.has("auto"))
                uiScaleAuto = c.num("auto", 1.0) != 0.0;
            if (c.has("dpi"))
                uiDpiOverride = glm::clamp((float)c.num("dpi", 0.0), 0.0f, 4.0f);
            if (harnessUi_)
                updateUiScale(harnessUi_->input().screenH);
        }
        else if (sub == "open")
        {
            const std::string w = lower(pos(1));
            if (w == "info" || w == "viewer" || w == "view")
            {
                if (selectedSatIndex < 0)
                    fail("ui open " + w + ": select a satellite first");
                const SatOrbit &o = satOrbits[selectedSatIndex];
                if (!meshRenderer.typeMesh((int)o.typeIdx))
                    fail("ui open " + w + ": this satellite's type has no geometry model");
                openModelViewer((int)o.typeIdx, satTypes[o.typeIdx].name.c_str(), o.altM, selectedSatIndex, w != "info");
            }
            else if (w == "console")
                consoleOpen_ = true;
            else if (w == "trace")
            {
                if (selectedSatIndex < 0)
                    fail("ui open trace: select a satellite first");
                computeSelectedTrace();
            }
            else
            {
                WindowChrome *ch = chromeOf(w);
                if (!ch)
                    fail("ui open: settings, viewcontrols, trace, info, viewer, cine, bookmarks, reports, missions, weather, skyevents, satstats, photo, console");
                if (ch == &photoChrome && phone::active())
                    fail("ui open photo: no photo mode on a phone");
                ch->open = true;
                if (ch == &msChrome)
                {
                    msNextWall = msPinWall = -1e300;
                    if (c.has("tab"))
                    {
                        const std::string t = lower(c.str("tab"));
                        msTab = t == "ongoing" ? 1 : (t == "kessler" || t == "tracker" || t == "controls") ? 2
                              : (t == "reflectors" || t == "reflector" || t == "sites") ? 3
                              : (t == "mitigation" || t == "lab" || t == "starmind") ? 4 : 0;
                    }
                }
                if (ch == &skChrome && c.has("tab"))
                {
                    const std::string t = lower(c.str("tab"));
                    skTab = (t == "spaceweather" || t == "space" || t == "weather" || t == "aurora") ? 1 : 0;
                }
                if (ch == &satStatsChrome)
                {
                    satStatsWant(4);
                    if (c.has("tab"))
                    {
                        const std::string t = lower(c.str("tab"));
                        int tid = (t == "time" || t == "curve" || t == "overtime") ? 1 : (t == "dist" || t == "distribution" ? 2 : 0);
                        satStatsConfigure(NAN, -1, -1, -1, -1, tid, -1, -1);
                    }
                }
                if (ch == &wxChrome)
                {
                    wxRowsWall = -1e300;
                    if (c.has("tab"))
                    {
                        const std::string t = lower(c.str("tab"));
                        wxTab = t == "storms" ? 1 : t == "controls" ? 2 : (t == "cyclones" || t == "cyclone" || t == "named") ? 3 : 0;
                    }
                }
            }
            if (c.has("tab") && lower(pos(1)) != "missions" && lower(pos(1)) != "mission" && lower(pos(1)) != "weather" &&
                lower(pos(1)) != "skyevents" && lower(pos(1)) != "sky" && lower(pos(1)) != "satstats" &&
                lower(pos(1)) != "stats")
            {
                const int t = settingsTabIndexByName(c.str("tab"));
                if (t < 0)
                    fail("ui open: unknown settings tab '" + c.str("tab") + "'");
                settingsActiveTab = t;
                phoneSettingsDirect_ = true;
                phoneSettingsList(0);
                if (settingsTabIsAdvanced(t)) // (buildSettingsTabbedBody)
                    showAdvancedSettings = true;
            }
            uiVisible = true;
        }
        else if (sub == "reset")
        {
            // ui reset <name|all> (2026-10-21): forget a window's position and size, so it opens at its default for
            // the current screen (the low-resolution check opens each window fresh at every size).
            auto reset = [](WindowChrome &ch)
            {
                ch.x = ch.y = -1.0f;
                ch.w = ch.h = 0.0f;
            };
            if (lower(pos(1)) == "all" || pos(1).empty())
                for (WindowChrome *ch : {&settingsChrome, &viewControlsChrome, &traceChrome, &infoChrome, &viewerChrome,
                                         &cineChrome, &bmChrome, &msChrome, &rpChrome, &wxChrome, &skChrome,
                                         &satStatsChrome, &photoChrome})
                    reset(*ch);
            else if (WindowChrome *ch = chromeOf(pos(1)))
                reset(*ch);
            else
                fail("ui reset: settings, viewcontrols, trace, info, viewer, cine, bookmarks, reports, missions, satstats, photo, all");
        }
        else if (sub == "close")
        {
            if (lower(pos(1)) == "all")
                consoleOpen_ = settingsChrome.open = viewControlsChrome.open = traceChrome.open = infoChrome.open =
                    viewerChrome.open = cineChrome.open = bmChrome.open = msChrome.open = rpChrome.open = wxChrome.open =
                        skChrome.open = lexChrome.open = satStatsChrome.open = photoChrome.open = false;
            else if (lower(pos(1)) == "console")
                consoleOpen_ = false;
            else if (WindowChrome *ch = chromeOf(pos(1)))
                ch->open = false;
            else
                fail("ui close: settings, viewcontrols, trace, info, viewer, cine, bookmarks, reports, missions, weather, skyevents, satstats, photo, console, all");
        }
        else
            fail("ui: show | hide | scale <x> | open <window> [tab=<name>] | close <window|all> | hint | dump [name] | "
                 "click <ElementId>[:index] | type <text> | key <name> | scroll <ElementId> <px> | phone <page>");
        r["message"] = "ui " + sub + (pos(1).empty() ? "" : " " + pos(1));
        return Status::Done;
    }();
    if (n == "window") return SAT_OWN
    {
        if (a.frame == 0)
        {
            int w = 0, h = 0;
            if (sscanf(pos(0).c_str(), "%dx%d", &w, &h) != 2 || w < 64 || h < 64)
                fail("window: <W>x<H>, e.g. 1280x720");
            a.scratch["w"] = w;
            a.scratch["h"] = h;
            glfwSetWindowSize(win, w, h);
            harness::placeWindow(win); // (a larger one would grow onto the next monitor)
            return Status::Pending;
        }
        const int w = a.scratch["w"], h = a.scratch["h"];
        if (ctx_ && (int)ctx_->swapExtent.width == w && (int)ctx_->swapExtent.height == h)
        {
            r["message"] = "window " + std::to_string(w) + "x" + std::to_string(h);
            return Status::Done;
        }
        if (a.frame > 120)
            fail("window: the swapchain did not reach the requested size (is it larger than the screen?)");
        return Status::Pending;
    }();

    // ── camera paths ────────────────────────────────────────────────────────────
    // ── video (SatelliteSimVideo.cpp, 2026-10-25) ───────────────────────────────
    if (n == "video") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        if (sub == "start")
        {
            VideoRecordOptions o;
            const std::string name = safeName(pos(1).empty() ? "video" : pos(1));
            o.path = (std::filesystem::path(harnessRunner_->runDir()) / "videos" / (name + ".mp4")).string();
            const float fdt = harness::options().fixedDt;
            o.fps = c.num("fps", fdt > 0.0f ? std::round(1.0 / fdt) : 60.0);
            o.scale = (float)c.num("scale", 1.0);
            o.ui = c.flag("ui", false);
            o.encoder = c.str("encoder", "auto");
            o.bitrateKbps = (int)(c.num("bitrate", 0.0) * 1000.0);
            const std::string snd = lower(c.str("sound", "all"));
            const int sound = snd == "off" ? 0 : (snd == "ambience" ? 2 : 1);
            // forced=on: the player's every-frame recording (KB_VIDEO_FORCED): each frame drawn is one video frame and
            // the frame step is 1 / fps whatever --fixed-dt says (`video stop` then has frames == captures, 0 repeated).
            const bool forced = c.flag("forced", false);
            std::string err;
            if (!videoStart(o, true, err, sound, forced))
                fail("video start: " + err);
            r["forced"] = forced;
            r["file"] = o.path;
            r["encoder"] = video_.stats().value("encoder", std::string());
            r["width"] = video_.stats().value("width", 0);
            r["height"] = video_.stats().value("height", 0);
            r["message"] = "recording " + o.path;
            return Status::Done;
        }
        if (sub == "stop")
        {
            if (a.frame == 0)
            {
                if (!video_.busy())
                    fail("video stop: no video is recording");
                video_.stop();
            }
            if (video_.busy())
                return Status::Pending;
            r = video_.lastResult();
            r["message"] = "wrote " + r.value("file", std::string()) + " (" + std::to_string(r.value("frames", 0)) +
                           " frames, " + std::to_string(r.value("dropped", 0)) + " dropped)";
            return Status::Done;
        }
        if (sub.empty() || sub == "state")
        {
            r["state"] = video_.recording() ? "recording" : (video_.busy() ? "finishing" : "idle");
            r["forced"] = videoForcedActive();
            if (videoForcedActive())
                r["forced_speed"] = videoForcedSpeed_; // the frame step / the wall time a frame takes, eased
            r["video"] = video_.busy() ? video_.stats() : video_.lastResult();
            r["ffmpeg_on_path"] = ffmpegOnPath();
            return Status::Done;
        }
        fail("video: start [name] [fps=] [scale=] [ui=on] [forced=on] [encoder=auto|mf|ffmpeg] [bitrate=<Mbps>] | stop | state");
    }();

    if (n == "path") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        if (sub == "clear")
        {
            cineKeys().clear();
            r["message"] = "path cleared";
            return Status::Done;
        }
        if (sub == "key")
        {
            // Unspecified channels inherit from the previous key (the current view for the first).
            HarnessCamKey k;
            if (!cineKeys().empty())
                k = cineKeys().back();
            else
            {
                k.lat = obsLatDeg;
                k.lon = obsLonDeg;
                k.alt = obsHeightOffset;
                k.az = camera.azDeg;
                k.el = camera.elDeg;
                k.fov = camera.fovYDeg;
            }
            k.t = parseNum(pos(1), "path key <t>");
            if (!cineKeys().empty() && k.t <= cineKeys().back().t)
                fail("path key: times must increase");
            k.hasSim = false;
            if (c.has("lat"))
                k.lat = c.num("lat", 0.0);
            if (c.has("lon"))
            {
                // Unwrap against the previous key so a path crossing the antimeridian goes the short way.
                double lon = c.num("lon", 0.0);
                if (!cineKeys().empty())
                    while (lon - cineKeys().back().lon > 180.0)
                        lon -= 360.0;
                if (!cineKeys().empty())
                    while (lon - cineKeys().back().lon < -180.0)
                        lon += 360.0;
                k.lon = lon;
            }
            if (c.has("alt"))
                k.alt = c.num("alt", 0.0);
            if (c.has("az"))
            {
                double az = c.num("az", 0.0);
                const double prev = cineKeys().empty() ? camera.azDeg : cineKeys().back().az;
                while (az - prev > 180.0)
                    az -= 360.0;
                while (az - prev < -180.0)
                    az += 360.0;
                k.az = az;
            }
            if (c.has("el"))
                k.el = c.num("el", 0.0);
            if (c.has("fov"))
                k.fov = c.num("fov", 60.0);
            if (c.has("sim"))
            {
                k.hasSim = true;
                k.simT = j2000FromIso(c.str("sim"));
            }
            if (c.has("simadd"))
            {
                // Relative to the current sim time at the moment the key is added.
                k.hasSim = true;
                k.simT = (double)simDayJ2000 * 86400.0 + simSecInDay + c.num("simadd", 0.0);
            }
            cineKeys().push_back(k);
            r["keys"] = cineKeys().size();
            r["message"] = "key " + std::to_string(cineKeys().size()) + " at t=" + pos(1);
            return Status::Done;
        }
        if (sub == "goto")
        {
            const double t = parseNum(pos(1), "path goto <t>");
            cineKeys();
            if (cine_.shots[cineShot_].followSat >= 0)
            {
                // A follow shot (2026-10-03): its keys are in the satellite's frame, so it goes through the
                // cinematic's own evaluation (a plain camera key would end follow mode).
                const bool one = cinePlayOneShot_;
                cinePlayOneShot_ = true;
                cineApplyAt(t - cine_.shots[cineShot_].keys.front().t, true);
                cinePlayOneShot_ = one;
            }
            else
                harnessApplyCam(harnessEvalPath(t));
            r["message"] = "path at t=" + pos(1);
            return Status::Done;
        }
        if (sub == "play")
        {
            // Plays the path at a fixed frame rate: every frame is exactly 1/fps of path time and of
            // frame time (the sim's eased quantities see a real 1/fps step). With record=<name> each
            // frame is captured (captures/<name>_00000.png ...) before the next is shown, so a slow
            // encode never drops or doubles a frame; sim time then comes from the path (or, without
            // sim keys, the time scale) rather than from however many frames the encode waited.
            if (a.frame == 0)
            {
                if (cineKeys().size() < 2)
                    fail("path play: add at least two keys (path key <t> ...)");
                const double fps = c.num("fps", 30.0);
                if (fps < 1.0 || fps > 240.0)
                    fail("path play: fps in [1, 240]");
                a.scratch["fps"] = fps;
                a.scratch["i"] = 0;
                a.scratch["n"] = (int)std::floor((cineKeys().back().t - cineKeys().front().t) * fps + 1e-6) + 1;
                a.scratch["record"] = c.str("record");
                // frames=i,j,...: record only those frames (the rest render at full speed: a benchmark that scores a
                // few sampled frames paid a PNG encode on every one).
                {
                    json only = json::array();
                    std::string fl = c.str("frames");
                    for (size_t p0 = 0; p0 < fl.size();)
                    {
                        size_t p1 = fl.find(',', p0);
                        if (p1 == std::string::npos) p1 = fl.size();
                        if (p1 > p0) only.push_back(std::stoi(fl.substr(p0, p1 - p0)));
                        p0 = p1 + 1;
                    }
                    a.scratch["only"] = only;
                }
                a.scratch["simStart"] = (double)simDayJ2000 * 86400.0 + simSecInDay;
                a.scratch["simRate"] = timePaused ? 0.0 : (double)kTimeScales[timeScaleIdx] * timeDir;
                a.scratch["pausedBefore"] = timePaused;
                a.scratch["captured"] = 0;
                a.scratch["cmSum"] = 0.0;
                a.scratch["totSum"] = 0.0;
                a.scratch["nT"] = 0;
                a.scratch["tots"] = json::array();   // review 22: per-frame GPU totals (spikes, not just the mean)
                a.scratch["adapt"] = json::array();  // the satellite adaptation per frame (sat_adapt_mag)
                harnessFixedDtOverride_ = (float)(1.0 / fps);
                timePaused = true; // the path owns the clock
                harnessTrack_ = 0;
                // video=<name> (2026-10-25): every frame of the path into videos/<name>.mp4 at the path's rate, lossless
                // (a frame is never dropped: the path waits for a free readback buffer). vscale= / ui= / encoder=.
                a.scratch["video"] = c.str("video");
                a.scratch["vStallMs"] = 0.0;
                a.scratch["vHeld"] = 0;
                if (!c.str("video").empty())
                {
                    VideoRecordOptions o;
                    o.path = (std::filesystem::path(harnessRunner_->runDir()) / "videos" / (safeName(c.str("video")) + ".mp4")).string();
                    o.fps = fps;
                    o.scale = (float)c.num("vscale", 1.0);
                    o.ui = c.flag("ui", false);
                    o.lossless = true;
                    o.encoder = c.str("encoder", "auto");
                    o.bitrateKbps = (int)(c.num("bitrate", 0.0) * 1000.0);
                    std::string err;
                    if (!videoStart(o, true, err))
                    {
                        harnessFixedDtOverride_ = 0.0f;
                        timePaused = a.scratch["pausedBefore"].get<bool>();
                        fail("path play video: " + err);
                    }
                }
            }
            const std::string rec = a.scratch["record"];
            const bool vid = !a.scratch["video"].get<std::string>().empty();
            // Wait for the last frame's COPY only, never its encode: every frame rendered while waiting runs
            // the temporal passes (clouds' history, sky TAA) at a still pose, so a recording took ~6 settle
            // frames between its frames and showed far less ghosting than a player sees (review 15). The
            // copy is read back at the start of the next frame (App::drawFrame, before buildUI); there
            // finalizeScreenshot joins the previous encode on the main thread, so the wait stalls the app
            // instead of rendering.
            if (!rec.empty() && screenshotCopyPending)
                finalizeScreenshotCopy(true); // (frames in flight: no extra still frame between recorded frames)
            if (!rec.empty() && (screenshotRequested || screenshotCopyPending))
                return Status::Pending;
            const int i = a.scratch["i"], nF = a.scratch["n"];
            if (vid && i < nF && !video_.canCapture())
            {
                // The encoder is behind (every readback buffer busy): wait briefly for the worker to free one rather
                // than render an extra still frame (that would run the temporal passes at a still pose).
                const double w0 = harness::nowS();
                while (!video_.canCapture() && harness::nowS() - w0 < 0.2 && video_.recording())
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                a.scratch["vStallMs"] = a.scratch["vStallMs"].get<double>() + (harness::nowS() - w0) * 1000.0;
                if (!video_.canCapture())
                {
                    a.scratch["vHeld"] = a.scratch["vHeld"].get<int>() + 1;
                    return Status::Pending;
                }
            }
            if (vid && i >= nF)
            {
                // Finish the file (the app keeps rendering while the worker drains and closes it).
                if (video_.recording())
                    video_.stop();
                if (video_.busy())
                    return Status::Pending;
            }
            if (i >= nF)
            {
                harnessFixedDtOverride_ = 0.0f;
                timePaused = a.scratch["pausedBefore"].get<bool>();
                r["frames"] = nF;
                // The GPU cost while moving (perf measures a still view): the mean over the frames after
                // the first three (the timings lag a frame; the first frames still run the still view's rate).
                if (a.scratch["nT"].get<int>() > 0)
                    r["gpu_ms_mean"] = {{"cloud_march", a.scratch["cmSum"].get<double>() / a.scratch["nT"].get<int>()},
                                        {"total", a.scratch["totSum"].get<double>() / a.scratch["nT"].get<int>()}};
                if (!a.scratch["tots"].empty())
                {
                    std::vector<double> t = a.scratch["tots"].get<std::vector<double>>();
                    std::sort(t.begin(), t.end());
                    r["gpu_total_ms_p90"] = t[std::min(t.size() - 1, (size_t)(0.9 * (double)t.size()))];
                    r["gpu_total_ms_max"] = t.back();
                    if (a.scratch.contains("worstFrame"))
                        r["gpu_worst_frame_ms"] = a.scratch["worstFrame"];
                }
                r["sat_adapt_mag"] = a.scratch["adapt"];
                if (!rec.empty())
                    r["pattern"] = harnessRunner_->capturePath(rec + "_%05d", ".png");
                if (vid)
                {
                    r["video"] = video_.lastResult();
                    r["video"]["stall_ms"] = a.scratch["vStallMs"];
                    r["video"]["held_frames"] = a.scratch["vHeld"];
                }
                r["message"] = "played " + std::to_string(nF) + " frames" +
                               (rec.empty() ? std::string() : " -> captures/" + rec + "_#####.png");
                return Status::Done;
            }
            if (i >= 3)
            {
                a.scratch["cmSum"] = a.scratch["cmSum"].get<double>() + gpuMsRaw[3];
                a.scratch["totSum"] = a.scratch["totSum"].get<double>() + gpuMsRawTotal;
                a.scratch["tots"].push_back(gpuMsRawTotal);
                if (gpuMsRawTotal > a.scratch.value("worst", 0.0))
                {
                    json w;
                    for (int b = 0; b < kGpuBuckets; ++b)
                        w[kGpuBucketKeys[b]] = gpuMsRaw[b];
                    w["frame"] = i;
                    a.scratch["worst"] = (double)gpuMsRawTotal;
                    a.scratch["worstFrame"] = w;
                }
                a.scratch["nT"] = a.scratch["nT"].get<int>() + 1;
            }
            // The satellite adaptation every frame (2026-12-10, issue_20261210_184158): pumping shows in this trace.
            if (i > 0)
                a.scratch["adapt"].push_back(std::round((double)satAdaptMag * 1000.0) / 1000.0);
            const double fps = a.scratch["fps"];
            const double tp = cineKeys().front().t + i / fps;
            HarnessCamKey k = harnessEvalPath(tp);
            if (!k.hasSim)
            {
                k.hasSim = true;
                k.simT = a.scratch["simStart"].get<double>() + a.scratch["simRate"].get<double>() * (tp - cineKeys().front().t);
            }
            harnessApplyCam(k);
            obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
            updatePositions((double)simDayJ2000 * 86400.0 + simSecInDay, 0.0f);
            if (vid)
                video_.requestFrame();
            bool recThis = !rec.empty();
            if (recThis && !a.scratch["only"].empty())
            {
                recThis = false;
                for (const auto &f : a.scratch["only"])
                    recThis = recThis || f.get<int>() == i;
            }
            if (recThis)
            {
                char nm[64];
                snprintf(nm, sizeof(nm), "_%05d", i);
                screenshotPath = harnessRunner_->capturePath(safeName(rec) + nm, ".png");
                screenshotIncludeUI = c.flag("ui", false);
                screenshotScale = (float)c.num("scale", 1.0);
                screenshotRequested = true;
            }
            a.scratch["i"] = i + 1;
            return Status::Pending;
        }
        fail("path: clear | key <t> [lat= lon= alt= az= el= fov= sim=<iso>|simadd=<s>] | goto <t> | play [fps=30] [record=name] [frames=i,j,..] [ui=on] [scale=s] [video=name] [vscale=s]");
    }();

    // ── overlays ────────────────────────────────────────────────────────────────
    if (n == "overlay") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        if (sub == "clear")
        {
            const std::string id = pos(1);
            harnessOverlays_.erase(std::remove_if(harnessOverlays_.begin(), harnessOverlays_.end(),
                                                  [&](const HarnessOverlay &o) { return id.empty() || o.id == id; }),
                                   harnessOverlays_.end());
            r["message"] = id.empty() ? "overlays cleared" : "overlay " + id + " cleared";
            return Status::Done;
        }
        if (sub != "text" && sub != "label")
            fail("overlay: text <id> \"<text>\" [x= y= size= align=left|center color=RRGGBB] | label <id> \"<text>\" target=<sel|sun|moon|planet> [size=] | clear [id]");
        HarnessOverlay o;
        o.id = pos(1);
        o.text = pos(2);
        if (o.id.empty())
            fail("overlay: an id is required");
        o.size = (float)c.num("size", sub == "text" ? 28.0 : 18.0);
        o.center = lower(c.str("align", "center")) != "left";
        if (c.has("color"))
        {
            unsigned rgb = (unsigned)strtoul(c.str("color").c_str(), nullptr, 16);
            o.color = glm::vec4((float)((rgb >> 16) & 255), (float)((rgb >> 8) & 255), (float)(rgb & 255), 255.0f);
        }
        if (sub == "text")
        {
            o.x = (float)c.num("x", 0.5);
            o.y = (float)c.num("y", 0.1);
        }
        else
        {
            const std::string tg = lower(c.str("target", "sel"));
            o.x = (float)c.num("dx", 14.0);
            o.y = (float)c.num("dy", -10.0);
            if (tg == "sel" || tg == "selection")
                o.target = 1;
            else if (tg == "sun")
                o.target = 2;
            else if (tg == "moon")
                o.target = 3;
            else
            {
                o.target = 4;
                for (int i = 0; i < kPlanetCount; ++i)
                    if (ieq(tg, kPlanetNames[i]))
                        o.planet = i;
                if (o.planet < 0)
                    fail("overlay label: target sel | sun | moon | <planet>");
            }
        }
        harnessOverlays_.erase(std::remove_if(harnessOverlays_.begin(), harnessOverlays_.end(),
                                              [&](const HarnessOverlay &e) { return e.id == o.id; }),
                               harnessOverlays_.end());
        harnessOverlays_.push_back(o);
        r["message"] = "overlay " + o.id;
        return Status::Done;
    }();

    // ── probe ───────────────────────────────────────────────────────────────────
    if (n == "probe") return SAT_OWN
    {
        // What the terrain algorithm computes for one pixel's ray (terrain_probe.comp): the seed
        // from the shared depth, the seeded and unseeded march (distance, steps), the DEM/detail at
        // the hit, and a 64-sample height profile along the ray. Pixel in full-resolution
        // coordinates, top-left origin (the same pixels a capture's PNG has).
        if (a.frame == 0)
        {
            if (!probePipeline)
                fail("probe: the probe pipeline failed to build");
            probePx = glm::vec2((float)parseNum(pos(0), "probe x"), (float)parseNum(pos(1), "probe y"));
            probeRequested = true;
            return Status::Pending;
        }
        if (a.frame < 1 + (int)(ctx_ ? ctx_->framesInFlight : 1u)) // (until its frame has finished: frames in flight)
            return Status::Pending;
        const glm::vec4 *v = static_cast<const glm::vec4 *>(probeMapped);
        auto v4 = [](const glm::vec4 &x) { return json::array({x.x, x.y, x.z, x.w}); };
        r["pixel"] = {probePx.x, probePx.y};
        r["obs_eff_h"] = v[0].x;
        r["t_exit"] = v[0].y;
        r["seed_depth"] = v[0].z >= 1e29f ? json("sky") : json(v[0].z);
        r["seed_sky"] = v[0].w > 0.5f;
        r["t_seed"] = v[6].y;
        r["march_gate"] = v[6].x > 0.5f;
        r["t_hit_seeded"] = v[1].x;
        r["steps_seeded"] = v[1].y;
        r["t_hit_from_eye"] = v[1].z;
        r["steps_from_eye"] = v[1].w;
        r["dir_enu"] = {v[2].x, v[2].y, v[2].z};
        r["pix_angle"] = v[2].w;
        r["t_base_sphere"] = {v[5].x, v[5].y};
        r["t_shell"] = {v[5].z, v[5].w};
        r["hit"] = {{"dem_h", v[3].x}, {"dem_mip3", v[3].y}, {"detail_h", v[3].z}, {"amp0", v[3].w},
                    {"rough", v[4].x}, {"ray_alt", v[4].y}, {"lat", v[4].z}, {"lon", v[4].w}};
        json prof = json::array();
        for (int i = 0; i < 64; ++i)
            prof.push_back(v4(v[8 + i]));
        r["profile_t_rayalt_dem_H"] = prof;
        char buf[200];
        snprintf(buf, sizeof(buf), "seed %s, hit %.0f m (%d steps) / from eye %.0f m (%d steps)",
                 v[0].w > 0.5f ? "SKY" : std::to_string((int)v[0].z).c_str(), v[1].x, (int)v[1].y, v[1].z, (int)v[1].w);
        r["message"] = buf;
        return Status::Done;
    }();

    // ── storms: the storm objects (SatelliteSimWeather.cpp). `storms` lists the nearest towers; `storms go [k=0]
    // [dist_km=60] [alt=1500] [el=6] [min_strength=0.6] [range_km=6000]` stands the observer dist_km from the k-th nearest
    // anvil-reaching tower, upwind of it, looking at it (time is left as it is: pause first to hold the storm). ──
    // ── weather: the Weather window (SatelliteSimWeatherWindow.cpp) ──
    // weather [state] | radar [range=50|150|400] [clouds=0|1] [labels=0|1] [loop=0|1] | go <k> [list=near|world] |
    // watch <k> [list=near|world] | tab radar|storms|controls
    // `fires [world=1]`: the wildfires in reach (and the worldwide count); `fires go [k] [view=side|under|orbit]
    // [local_h=16] [dist_km=] [alt=] [pyro=1]`: the k-th largest fire burning worldwide (by size), the clock moved to
    // local_h that day (if it burns then), the observer beside its column (side), under its plume looking at the Sun
    // (under) or above it (orbit, alt km).
    if (n == "fires") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        if (sub == "look")
        {
            // `fires look [k] [what=head|plume]`: aim the camera at the k-th nearest fire in reach (its head, or its
            // smoke 1.5 km up and 10 km downwind).
            const int k = std::max(0, std::atoi(pos(1).c_str()));
            if (k >= (int)firesNow.size()) fail("fires look: no such fire in reach");
            const FireNow &fn = firesNow[k];
            const double tT = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const double la = glm::radians(fn.f.latDeg), lo = glm::radians(fn.f.lonDeg);
            const glm::dvec3 G(std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la));
            const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), G)), north = glm::cross(G, east);
            glm::dvec2 q = wx::fireFrontAt(fn.f, fn.s, 0.0);
            double z = 0.0;
            if (lower(c.str("what")) == "plume")
            {
                // (the smoke an hour old, where the streak has carried it)
                const glm::dvec3 sm = wx::fireSmokeAt(fn.f, fn.s, tT, c.num("age_h", 1.0) * 3600.0,
                                                      wx::fireInjectionHeightM(fn.f, fn.s, tT));
                q = glm::dvec2(sm.x, sm.y);
                z = sm.z;
            }
            const glm::dvec3 P = glm::normalize(G + (east * q.x + north * q.y) / 6371000.0) * (6371000.0 + fn.groundM + z);
            const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
            const glm::dvec3 eye = up * (double)obsEyeRadiusM();
            const glm::dvec3 oE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), up) + glm::dvec3(1e-12, 0, 0));
            const glm::dvec3 oN = glm::cross(up, oE);
            const glm::dvec3 d = glm::normalize(P - eye);
            aimCameraAzEl((float)glm::degrees(std::atan2(glm::dot(d, oE), glm::dot(d, oN))),
                          (float)glm::degrees(std::asin(std::clamp(glm::dot(d, up), -1.0, 1.0))));
            r["range_km"] = fn.rangeKm;
            r["message"] = "looking at fire " + std::to_string(k) + " (" + std::to_string((int)fn.rangeKm) + " km)";
            return Status::Done;
        }
        if (sub == "go")
        {
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            std::vector<wx::Fire> all;
            wx::firesWorld(tNow, biomeMap, wildfireRate, all);
            if (c.num("pyro", 0.0) > 0.0)
                all.erase(std::remove_if(all.begin(), all.end(), [](const wx::Fire &f) { return f.pyro < 0.5f; }), all.end());
            if (all.empty()) fail("fires go: none burning");
            const std::string view = c.has("view") ? lower(c.str("view")) : std::string("side");
            // The clock: the moment at local_h (local solar time) nearest now while the fire burns (>= 3 h old). The
            // k-th largest of the fires that burn at such a moment.
            const double lh = c.num("local_h", view == "under" ? 17.0 : 16.0);
            auto momentOf = [&](const wx::Fire &g) {
                double best = -1.0, bestD = 1e300;
                const double day0 = std::floor((tNow / 3600.0 + 12.0 + g.lonDeg / 15.0) / 24.0) * 24.0;
                for (int dd = -32; dd <= 32; ++dd)
                {
                    const double tT = (day0 + 24.0 * dd + lh - 12.0 - g.lonDeg / 15.0) * 3600.0;
                    if (tT < g.t0 + 3.0 * 3600.0 || tT > g.t0 + g.life - 1800.0) continue;
                    if (std::fabs(tT - tNow) < bestD) { bestD = std::fabs(tT - tNow); best = tT; }
                }
                return best;
            };
            std::sort(all.begin(), all.end(), [](const wx::Fire &a, const wx::Fire &b) { return a.size > b.size; });
            const int want = std::max(0, std::atoi(pos(1).c_str()));
            int seen = 0;
            wx::Fire f;
            double tPick = -1.0;
            for (const wx::Fire &g : all)
            {
                const double m = momentOf(g);
                if (m < 0.0) continue;
                // (a fire whose front has run onto ground that cannot burn makes no smoke or flames: skip it)
                if (wx::fireBurningShare(g, wx::fireStateAt(g, m), m, biomeMap) < 0.4) continue;
                if (seen++ == want) { f = g; tPick = m; break; }
            }
            if (tPick < 0.0) fail("fires go: no fire burns at that local time");
            {
                const double days = std::floor(tPick / 86400.0);
                simDayJ2000 = (int64_t)days;
                simSecInDay = tPick - days * 86400.0;
            }
            const double tT = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const wx::FireState fs = wx::fireStateAt(f, tT);
            const double la = glm::radians(f.latDeg), lo = glm::radians(f.lonDeg);
            const glm::dvec3 G(std::cos(la) * std::cos(lo), std::cos(la) * std::sin(lo), std::sin(la));
            const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), G)), north = glm::cross(G, east);
            const glm::dvec2 head = wx::fireEdgeAt(fs, 0.0);
            const glm::dvec3 Hd = glm::normalize(G + (east * head.x + north * head.y) / 6371000.0);
            // (the smoke's direction: the wind at ~0.85 of its top, Wildfire.h windAt, so the side view sees the column from
            // the side; the burnt ellipse's axis from orbit)
            const glm::dvec2 wSm = wx::windAt(G, 0.85 * fs.plumeTopM, tT);
            const glm::dvec3 wv = view != "orbit" && glm::length(wSm) > 0.1
                                      ? glm::normalize(east * wSm.x + north * wSm.y)
                                      : east * std::sin(fs.windAz) + north * std::cos(fs.windAz);
            const glm::dvec3 cv = glm::cross(G, wv);
            glm::dvec3 oe;
            double altM;
            if (view == "under")
            {
                // A point of the plume dist_km downwind at ~0.85 of its top; the eye on the ground on the far side of it
                // from the Sun, so the Sun is seen through the smoke.
                // (the smoke age_h old, where the streak has carried it: wx::fireSmokeAt)
                const glm::dvec3 sm = wx::fireSmokeAt(f, fs, tT, c.num("age_h", 1.5) * 3600.0, wx::fireInjectionHeightM(f, fs, tT));
                const glm::dvec3 si = sunDirEciAt(tT);
                const double g = earthRotationAngle(tT);
                const glm::dvec3 se(si.x * std::cos(g) + si.y * std::sin(g), -si.x * std::sin(g) + si.y * std::cos(g), si.z);
                const glm::dvec3 Tp = glm::normalize(G + (east * sm.x + north * sm.y) / 6371000.0);
                const double sel = std::max(std::asin(std::clamp(glm::dot(se, Tp), -1.0, 1.0)), glm::radians(3.0));
                glm::dvec3 sh = se - Tp * glm::dot(se, Tp);
                sh = glm::length(sh) > 1e-9 ? glm::normalize(sh) : wv;
                const double back = std::min(sm.z / std::tan(sel), 60000.0);
                oe = glm::normalize(Tp - sh * (back / 6371000.0));
                altM = c.num("alt", 30.0);
            }
            else if (view == "orbit")
            {
                oe = glm::normalize(Hd - cv * (c.num("dist_km", 300.0) * 1000.0 / 6371000.0));
                altM = c.num("alt", 400.0) * 1000.0;
            }
            else
            {
                oe = glm::normalize(Hd - cv * (c.num("dist_km", 30.0) * 1000.0 / 6371000.0) - wv * (c.num("back_km", 8.0) * 1000.0 / 6371000.0));
                altM = c.num("alt", 700.0);
            }
            if (followActive) stopFollow();
            camSetEyeDir(oe);
            obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
            obsHeightOffset = std::max(0.0f, std::max(obsTerrainH, 0.0f) + (float)altM);
            const glm::dvec3 oEast = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), oe)), oNorth = glm::cross(oe, oEast);
            double az, el;
            if (view == "under")
            {
                const glm::dvec3 si = sunDirEciAt(tT);
                const double g = earthRotationAngle(tT);
                const glm::dvec3 se(si.x * std::cos(g) + si.y * std::sin(g), -si.x * std::sin(g) + si.y * std::cos(g), si.z);
                az = glm::degrees(std::atan2(glm::dot(se, oEast), glm::dot(se, oNorth)));
                el = glm::degrees(std::asin(std::clamp(glm::dot(se, oe), -1.0, 1.0)));
            }
            else
            {
                const glm::dvec3 to3 = Hd - oe * glm::dot(Hd, oe);
                az = glm::degrees(std::atan2(glm::dot(to3, oEast), glm::dot(to3, oNorth)));
                const double dist = std::acos(std::clamp(glm::dot(Hd, oe), -1.0, 1.0)) * 6371000.0;
                el = view == "orbit" ? -glm::degrees(std::atan2(altM, dist)) : glm::degrees(std::atan2(0.4 * fs.plumeTopM - altM, dist));
            }
            aimCameraAzEl((float)az, (float)c.num("el", el));
            cv2HistoryValid = false;
            skyTaaHistValid = false;
            fireCacheRate = -1.0f;   // rescan
            r["fire"] = {{"id", std::to_string(f.id)}, {"lat", f.latDeg}, {"lon", f.lonDeg}, {"size", f.size},
                         {"pyro", f.pyro > 0.5f}, {"biome", wx::biomeName(biomeMap.at(f.latDeg, f.lonDeg))},
                         {"activity", fs.activity}, {"head_km", fs.headM / 1000.0}, {"plume_top_m", fs.plumeTopM},
                         {"age_h", fs.ageS / 3600.0}, {"life_d", f.life / 86400.0}};
            r["message"] = std::string("fire in ") + wx::biomeName(biomeMap.at(f.latDeg, f.lonDeg)) + ", size " +
                           std::to_string(f.size).substr(0, 4) + ", view " + view;
            return Status::Done;
        }
        r = wildfiresJson(c.num("world", 0.0) > 0.0);
        r["haboobs_now"] = haboobsNow;
        r["haboob_nearest_km"] = haboobNearestKm;
        {
            // The dust grid (the walls drawn as cloud): its cells with a wall, and the nearest one (e > 0.3) from the eye.
            double nearKm = -1.0, eMax = 0.0;
            const int G = (int)kDustGridN;
            if (dustGridCellM > 0.0 && dustGridCpu.size() == (size_t)G * G)
                for (int y = dustBox.y; y < dustBox.w; ++y)
                    for (int x = dustBox.x; x < dustBox.z; ++x)
                    {
                        const double e = (dustGridCpu[(size_t)y * G + x] & 0xFFFFu) / 65535.0;
                        eMax = std::max(eMax, e);
                        if (e < 0.3) continue;
                        const double d = std::hypot(x - 0.5 * G + 0.5, y - 0.5 * G + 0.5) * dustGridCellM / 1000.0;
                        if (nearKm < 0.0 || d < nearKm) nearKm = d;
                    }
            r["dust_grid"] = {{"on", haboobField}, {"walls", dustWallsNow}, {"cells", dustCellsNow}, {"cell_m", dustGridCellM},
                              {"ms", dustGridMs}, {"nearest_wall_km", nearKm}, {"e_max", eMax}};
        }
        r["message"] = std::to_string(firesNow.size()) + " fires in reach" +
                       (r.contains("world_count") ? ", " + std::to_string(r["world_count"].get<size_t>()) + " worldwide" : std::string());
        return Status::Done;
    }();
    // `haboob [hours=48] [dist_km=40] [alt=] [kind=squall|mcs|super|multi] [k=0]`: the k-th storm (an organised one by
    // default) over the biome map's dust (> 0.4 at its centre) with the Sun > 10 deg there and >= 2 h old in the next
    // `hours`; the clock set to it, the observer dist_km ahead of its motion on the ground, looking back at it.
    if (n == "haboob") return SAT_OWN
    {
        if (!stormCatalog || !biomeMap.ready()) fail("haboob: no storm catalog / biome map");
        if (!c.has("kind") && !c.has("k"))
        {
            // The Weather window's Haboob card (its forward search on the scout catalog, run to its end; the main catalog
            // must not be asked about other times: it evicts the bins the renderer needs), then its Go to: aloft= 1 = 30 km
            // ahead and 3 km up, else 9 km ahead on the ground.
            weatherFeaturedRestart((double)simDayJ2000 * 86400.0 + simSecInDay);
            weatherFeaturedFinish(20.0);
            if (kHaboobsRetired) fail("haboob: haboobs were retired (Weather v2, 2026-11-06)");
            if (!wxFeat[kFeatHaboob].found) fail("haboob: none found in the search's window (48 h)");
            std::string msg;
            r["in_min"] = (wxFeat[kFeatHaboob].tEvent - ((double)simDayJ2000 * 86400.0 + simSecInDay)) / 60.0;
            {
                // (diagnostics: the front the Watch reads at the event's moment)
                const WxFeatured &F = wxFeat[kFeatHaboob];
                const double tE = std::max(F.tEvent, (double)simDayJ2000 * 86400.0 + simSecInDay);
                std::vector<wx::Tower> tw;
                std::vector<wx::Shield> shl;
                haboobStormParts(*stormCatalog, F.storm, tE, tw, shl);
                std::vector<HaboobPoint> pts;
                haboobFrontOf(F.storm, tE, pts, &tw, stormCatalog.get());
                double maxDust = 0.0, maxS = 0.0, maxK = 0.0;
                int nOn = 0;
                auto latOf = [](const glm::dvec3 &e) { return glm::degrees(std::asin(std::clamp(e.z, -1.0, 1.0))); };
                auto lonOf = [](const glm::dvec3 &e) { return glm::degrees(std::atan2(e.y, e.x)); };
                for (const HaboobPoint &q : pts)
                {
                    const double d = biomeMap.dustAt(latOf(q.dir), lonOf(q.dir));
                    maxDust = std::max(maxDust, d);
                    maxS = std::max(maxS, q.strength);
                    maxK = std::max(maxK, haboobPointK(q));
                    nOn += haboobPointK(q) >= 0.08 ? 1 : 0;
                }
                r["diag"] = {{"towers", tw.size()}, {"points", pts.size()}, {"max_dust", maxDust}, {"max_strength", maxS},
                             {"max_k", maxK}, {"points_k_ok", nOn}, {"kind", wx::stormKindName(F.storm.kind)},
                             {"age_h", (tE - F.storm.t0) / 3600.0}, {"lat", latOf(F.earth)}, {"lon", lonOf(F.earth)}};
            }
            if (!weatherFeaturedAct(kFeatHaboob, c.num("aloft", 0.0) > 0.0 ? 1 : 0, msg)) fail("haboob: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const std::string kind = lower(c.str("kind"));
        const int want = (int)c.num("k", 0.0);
        int seen = 0;
        const wx::Storm *pick = nullptr;
        double tPick = 0.0;
        std::vector<uint64_t> tried;
        for (int step = 0; step <= (int)(c.num("hours", 48.0) * 2.0) && !pick; ++step)
        {
            const double tt = tNow + 1800.0 * step;
            std::vector<const wx::Storm *> v;
            stormCatalog->stormsAt(tt, v);
            for (const wx::Storm *S : v)
            {
                if (pick) break;
                if (S->kind == wx::StormKind::AirMass || S->kind == wx::StormKind::Tropical) continue;
                if (kind == "squall" && S->kind != wx::StormKind::SquallLine) continue;
                if (kind == "mcs" && S->kind != wx::StormKind::Mcs) continue;
                if (kind == "super" && S->kind != wx::StormKind::Supercell) continue;
                if (kind == "multi" && S->kind != wx::StormKind::Multicell) continue;
                if (kind.empty() && !wx::isLineSystem(S->kind)) continue;
                if (tt - S->t0 < 7200.0 || tt > S->t0 + S->life * 0.7) continue;
                if (std::find(tried.begin(), tried.end(), S->id) != tried.end()) continue;
                const double phh = cloudDriftRate * (tt - kCloudDriftEpochS) + cloudDriftPhaseOffset;
                const glm::dvec3 m = glm::normalize(S->centreAt(tt));
                const glm::dvec3 e(m.x * std::cos(phh) + m.y * std::sin(phh), -m.x * std::sin(phh) + m.y * std::cos(phh), m.z);
                const double lat = glm::degrees(std::asin(std::clamp(e.z, -1.0, 1.0))), lon = glm::degrees(std::atan2(e.y, e.x));
                if (biomeMap.dustAt(lat, lon) < 0.4f) continue;
                const glm::dvec3 si = sunDirEciAt(tt);
                const double g = earthRotationAngle(tt);
                const glm::dvec3 se(si.x * std::cos(g) + si.y * std::sin(g), -si.x * std::sin(g) + si.y * std::cos(g), si.z);
                if (glm::dot(glm::normalize(se), e) < std::sin(glm::radians(10.0))) continue;
                tried.push_back(S->id);
                if (seen++ == want) { pick = S; tPick = tt; }
            }
        }
        if (!pick) fail("haboob: no organised storm over dust by day in that window");
        {
            const double days = std::floor(tPick / 86400.0);
            simDayJ2000 = (int64_t)days;
            simSecInDay = tPick - days * 86400.0;
        }
        const wx::Storm S = *pick;   // (a copy: the catalog may evict)
        const double phh = cloudDriftRate * (tPick - kCloudDriftEpochS) + cloudDriftPhaseOffset;
        auto toE = [&](const glm::dvec3 &m) {
            return glm::dvec3(m.x * std::cos(phh) + m.y * std::sin(phh), -m.x * std::sin(phh) + m.y * std::cos(phh), m.z);
        };
        const glm::dvec3 cm = glm::normalize(S.centreAt(tPick));
        const glm::dvec3 ce = glm::normalize(toE(cm));
        glm::dvec3 mv = glm::length(S.vel) > 0.5 ? glm::normalize(glm::cross(glm::normalize(glm::cross(S.pos0, S.vel)), cm))
                                                 : glm::normalize(glm::dvec3(S.shear));
        glm::dvec3 me = toE(mv);
        me = glm::normalize(me - ce * glm::dot(me, ce));
        const glm::dvec3 oe = glm::normalize(ce + me * (c.num("dist_km", 28.0) * 1000.0 / 6371000.0));
        if (followActive) stopFollow();
        camSetEyeDir(oe);
        obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
        obsHeightOffset = std::max(0.0f, std::max(obsTerrainH, 0.0f) + (float)c.num("alt", 20.0));
        const glm::dvec3 oEast = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), oe)), oNorth = glm::cross(oe, oEast);
        const glm::dvec3 to3 = ce - oe * glm::dot(ce, oe);
        const double az = glm::degrees(std::atan2(glm::dot(to3, oEast), glm::dot(to3, oNorth)));
        aimCameraAzEl((float)az, (float)c.num("el", 4.0));
        cv2HistoryValid = false;
        skyTaaHistValid = false;
        for (double &bb : cv2WxBakedT) bb = -1e30;
        r["storm"] = {{"id", std::to_string(S.id)}, {"kind", wx::stormKindName(S.kind)}, {"age_h", (tPick - S.t0) / 3600.0},
                      {"lat", glm::degrees(std::asin(std::clamp(ce.z, -1.0, 1.0)))}, {"lon", glm::degrees(std::atan2(ce.y, ce.x))},
                      {"speed_mps", glm::length(S.vel)}};
        r["message"] = std::string(wx::stormKindName(S.kind)) + " over dust, " +
                       std::to_string((tPick - tNow) / 3600.0).substr(0, 5) + " h ahead";
        return Status::Done;
    }();
    // `biome [<lat> <lon>] [export=<png>]`: the land-cover map (Biome.h) at a point (class, fuel, dust, the season's
    // dryness now), or at the observer; export= writes the class map as a colour PNG (in the run folder).
    if (n == "biome") return SAT_OWN
    {
        if (!biomeMap.ready()) fail("biome: no map");
        if (c.has("export"))
        {
            const std::string path = harnessRunner_ ? harnessRunner_->capturePath(c.str("export"), ".png") : c.str("export") + ".png";
            if (!biomeMap.exportPng(path)) fail("biome: could not write " + path);
            r["path"] = path;
        }
        const double lat = pos(0).empty() ? (double)obsLatDeg : std::atof(pos(0).c_str());
        const double lon = pos(1).empty() ? (double)obsLonDeg : std::atof(pos(1).c_str());
        const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
        const double doy = std::fmod(t / 86400.0 + 0.5, 365.2422);
        const wx::Biome b = biomeMap.at(lat, lon);
        r["lat_deg"] = lat;
        r["lon_deg"] = lon;
        r["biome"] = wx::biomeName(b);
        r["fuel"] = biomeMap.fuelAt(lat, lon);
        r["dust"] = biomeMap.dustAt(lat, lon);
        r["dryness_now"] = wx::BiomeMap::seasonalDryness(lat, doy);
        r["message"] = std::string(wx::biomeName(b)) + ", fuel " + std::to_string(biomeMap.fuelAt(lat, lon)).substr(0, 4) +
                       ", dust " + std::to_string(biomeMap.dustAt(lat, lon)).substr(0, 4);
        return Status::Done;
    }();
    if (n == "weather") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        auto rowsOf = [&](const std::string &l) -> const std::vector<WxStormRow> & { return l == "world" ? wxWorld : wxNear; };
        if (sub == "radar")
        {
            wxChrome.open = true;
            uiVisible = true;
            wxTab = 0;
            if (c.has("range"))
            {
                const double km = c.num("range", 150.0);
                wxRangeIdx = km <= 90.0 ? 0 : km <= 250.0 ? 1 : 2;
            }
            if (c.has("clouds")) wxShowClouds = c.num("clouds", 1.0) != 0.0;
            if (c.has("labels")) wxShowLabels = c.num("labels", 1.0) != 0.0;
            if (c.has("loop")) wxLoop = c.num("loop", 0.0) != 0.0;
            r = weatherWindowJson();
            r["message"] = "radar: " + std::to_string(r["radar"]["raining_cells"].get<int>()) + " raining cells, max " +
                           std::to_string((int)std::lround(r["radar"]["max_dbz"].get<float>())) + " dBZ, " +
                           std::to_string(r["radar"]["gpu_ms"].get<float>()).substr(0, 5) + " ms GPU";
            return Status::Done;
        }
        // `weather events` — the Storms tab's featured events (the forward search run to its end first);
        // `weather event <tornado|hurricane|haboob|supercell|line|waterspout|wildfire> [act=0-3]` — act 0 (default) presses
        // that card's one Watch button; the other acts are views the cards no longer offer (tornado / waterspout 1 aloft
        // mid-life, 2 a minute before touchdown; hurricane 1 the eye, 2 its next landfall, 3 the next major at its peak;
        // haboob 1 aloft; supercell / line 1 the old Go to now, 2 its tornado / passage; wildfire 1 from orbit).
        if (sub == "events" || sub == "event")
        {
            weatherRefreshRows(true);
            weatherFeaturedFinish(20.0);   // (the search to its end on its worker; a window opened this frame starts it here)
            if (wxFireJob.valid()) { wxFireJob.wait(); weatherFeaturedUpdate(); }
            if (sub == "events")
            {
                r["events"] = weatherFeaturedJson();
                r["message"] = std::string("events, search ") + (wxScanDone ? "done" : "not done");
                return Status::Done;
            }
            static const char *kNames[kFeatCount] = {"tornado", "hurricane", "haboob", "supercell", "line", "waterspout", "wildfire"};
            int slot = -1;
            for (int s = 0; s < kFeatCount; ++s)
                if (lower(pos(1)) == kNames[s]) slot = s;
            if (slot < 0) fail("weather event: name one of tornado hurricane haboob supercell line waterspout wildfire");
            std::string msg;
            if (!weatherFeaturedAct(slot, (int)c.num("act", 0.0), msg))
                fail("weather event: " + msg);
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "go" || sub == "watch" || sub == "tornado" || sub == "passage")
        {
            weatherRefreshRows(true);
            const std::vector<WxStormRow> &rows = rowsOf(lower(c.str("list")));
            uint64_t id = 0;
            if (pos(1).empty() && (sub == "tornado" || sub == "passage"))
            {   // the first listed storm (near, then worldwide) with that milestone ahead
                const double now = (double)simDayJ2000 * 86400.0 + simSecInDay;
                for (const auto *lst : {&wxNear, &wxWorld})
                    for (const WxStormRow &w : *lst)
                        if (!id && (sub == "tornado" ? w.tTorn0 > now - 60.0 : w.tPass > now)) id = w.id;
                if (!id) fail("weather " + sub + ": no listed storm has one ahead");
            }
            else
            {
                const int k = std::atoi(pos(1).c_str());
                if (k < 0 || k >= (int)rows.size())
                    fail("weather " + sub + ": no storm " + std::to_string(k) + " (" + std::to_string(rows.size()) + " listed)");
                id = rows[(size_t)k].id;
            }
            std::string msg;
            const bool ok = sub == "go" ? weatherGoToStorm(id, msg) : sub == "tornado" ? weatherWatchTornado(id, msg)
                          : sub == "passage" ? weatherWatchPassage(id, msg) : weatherWatchStormNow(id, msg);
            if (!ok)
                fail("weather " + sub + ": " + msg);
            wxSelStorm = id;
            r["message"] = msg;
            return Status::Done;
        }
        // `weather cyclones`: the Cyclones tab's lists (active, the season, the next per basin, the selected one's
        // milestones). `weather cyclone <name|id|k (active index)> [basin=0-5] [go=near|orbit|eye|landfall] [watch=1]
        // [milestone=<i>]`: select one (from the active list, then the season, then the next per basin) and act.
        if (sub == "cyclones")
        {
            wxChrome.open = true;
            uiVisible = true;
            wxTab = 3;
            if (c.has("basin")) { wxCycBasin = std::clamp((int)c.num("basin", 0.0), 0, 5); wxCycWall = -1e300; }
            r = weatherCyclonesJson();
            r["message"] = std::to_string(r["active"].size()) + " active, " + std::to_string(r["season"].size()) +
                           " in the season list";
            return Status::Done;
        }
        if (sub == "cyclone")
        {
            wxChrome.open = true;
            uiVisible = true;
            wxTab = 3;
            if (c.has("basin")) wxCycBasin = std::clamp((int)c.num("basin", 0.0), 0, 5);
            weatherRefreshCyclones(true);
            const std::string want = lower(pos(1));
            uint64_t id = 0;
            for (const auto *lst : {&wxCycActive, &wxCycSeason, &wxCycNext})
            {
                for (const wx::Cyclone &cy : *lst)
                    if (lower(cy.name) == want || std::to_string(cy.id) == want) { id = cy.id; break; }
                if (id) break;
            }
            if (!id && !want.empty() && std::all_of(want.begin(), want.end(), ::isdigit) && std::stoul(want) < wxCycActive.size())
                id = wxCycActive[std::stoul(want)].id;
            if (!id && want == "strongest" && !wxCycActive.empty())
                id = wxCycActive.front().id;
            if (!id)
                fail("weather cyclone: no cyclone '" + pos(1) + "' listed (active, the season of basin " +
                     std::to_string(wxCycBasin) + ", the next per basin)");
            wxSelCyclone = id;
            std::string msg = "selected";
            bool ok = true;
            if (c.has("go"))
            {
                const std::string g = lower(c.str("go"));
                ok = weatherGoToCyclone(id, g == "orbit" ? 1 : g == "eye" ? 2 : g == "landfall" ? 3 : 0, msg);
            }
            else if (c.num("watch", 0.0) != 0.0)
                ok = weatherWatchCyclone(id, msg);
            else if (c.has("milestone"))
            {
                // milestone=<index> or a word of its label (landfall, peak, genesis, named, rapid, dissipation...)
                const std::string m = lower(c.str("milestone"));
                int idx = -1;
                if (!m.empty() && std::all_of(m.begin(), m.end(), ::isdigit))
                    idx = std::atoi(m.c_str());
                else if (const wx::Cyclone *cy = weatherCycloneById(id))
                {
                    std::vector<WxMilestone> ms;
                    weatherCycloneMilestones(*cy, ms);
                    for (int i = 0; i < (int)ms.size() && idx < 0; ++i)
                        if (lower(ms[(size_t)i].label).find(m) != std::string::npos)
                            idx = i;
                }
                ok = weatherCycloneMilestone(id, idx, msg);
            }
            if (!ok)
                fail("weather cyclone: " + msg);
            wxCycWall = -1e300;
            r = weatherCyclonesJson();
            r["message"] = msg;
            return Status::Done;
        }
        if (sub == "tab")
        {
            const std::string t = lower(pos(1));
            wxTab = t == "storms" ? 1 : t == "controls" ? 2 : (t == "cyclones" || t == "cyclone" || t == "named") ? 3 : 0;
            wxChrome.open = true;
            uiVisible = true;
            return Status::Done;
        }
        if (!sub.empty() && sub != "state")
            fail("weather: state | radar [range=50|150|400] [clouds=] [labels=] [loop=] | go <k> [list=near|world] | "
                 "watch <k> [list=] | cyclones [basin=] | cyclone <name|id|k> [go=near|orbit|eye|landfall] [watch=1] "
                 "[milestone=<i>] | tab radar|storms|cyclones|controls");
        r = weatherWindowJson();
        r["message"] = std::to_string(wxStormsAlive) + " storms alive, " + std::to_string(wxNear.size()) + " near";
        return Status::Done;
    }();
    if (n == "storms") return SAT_OWN
    {
        // `storms map [level=0..5]`: the congestus storms' map (storm_model 2) as it was made, and the cells it was made from.
        if (lower(pos(0)) == "map")
        {
            r["map"] = stormMapPicture((int)c.num("level", 2.0));
            return Status::Done;
        }
        // `storms lone [km=2000]`: the recorded cells of the mixed storms (storm_model 3), and how many pairs that near each other look alike.
        if (lower(pos(0)) == "lone")
        {
            r["lone"] = stormLoneJson(c.num("km", 2000.0));
            return Status::Done;
        }
        // A storm's centre now (map frame -> Earth-fixed), as a row like stormNearestJson's (for `go storm=`, `list`).
        auto stormRow = [&](const wx::Storm &S) -> json {
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const double ph = cloudDriftPhase(), cph = std::cos(ph), sph = std::sin(ph);
            const glm::dvec3 d = S.centreAt(tNow);
            const glm::dvec3 e(d.x * cph + d.y * sph, -d.x * sph + d.y * cph, d.z);
            const glm::dvec3 oe = glm::normalize(glm::dvec3(obsDir));
            const glm::dvec3 dE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), d) + glm::dvec3(1e-12, 0, 0));
            const glm::dvec3 dN = glm::cross(d, dE);
            const glm::dvec3 sh(S.shear);
            json row;
            row["storm_id"] = std::to_string(S.id);
            row["kind"] = wx::stormKindName(S.kind);
            row["lat_deg"] = glm::degrees(std::asin(std::clamp(e.z, -1.0, 1.0)));
            row["lon_deg"] = glm::degrees(std::atan2(e.y, e.x));
            row["dist_km"] = std::acos(std::clamp(glm::dot(e, oe), -1.0, 1.0)) * 6371.0;
            row["age_min"] = (tNow - S.t0) / 60.0;
            row["life_min"] = S.life / 60.0;
            row["linger_min"] = S.linger / 60.0;
            row["towers"] = S.towerCount;
            row["shear_bearing_deg"] = glm::degrees(std::atan2(glm::dot(sh, dE), glm::dot(sh, dN)));
            row["strength"] = 1.0;
            return row;
        };
        // A cyclone's row (Earth-fixed centre, like stormRow's).
        auto cycloneRow = [&](const wx::CycloneState &S) -> json {
            const glm::dvec3 e = S.earth;
            const glm::dvec3 oe = glm::normalize(glm::dvec3(obsDir));
            const glm::dvec3 dE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), e) + glm::dvec3(1e-12, 0, 0));
            const glm::dvec3 dN = glm::cross(e, dE);
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            json row;
            row["cyclone_id"] = std::to_string(S.c->id);
            row["name"] = S.c->name;
            row["basin"] = wx::cycloneBasinName(S.c->basin);
            row["kind"] = "tropical cyclone";
            row["category"] = S.category;
            row["category_name"] = wx::cycloneCategoryName(S.category, S.c->basin);
            row["vmax_mps"] = S.vmax;
            row["pressure_hpa"] = S.pressureHpa;
            row["lat_deg"] = glm::degrees(std::asin(std::clamp(e.z, -1.0, 1.0)));
            row["lon_deg"] = glm::degrees(std::atan2(e.y, e.x));
            row["dist_km"] = std::acos(std::clamp(glm::dot(e, oe), -1.0, 1.0)) * 6371.0;
            row["age_h"] = (tNow - S.c->t0) / 3600.0;
            row["life_h"] = S.c->life / 3600.0;
            row["peak_mps"] = S.c->vPeak;
            row["rmw_km"] = S.rmw / 1000.0;
            row["eye_km"] = S.eyeR / 1000.0;
            row["cdo_km"] = S.cdoR / 1000.0;
            row["over_land"] = S.overLand;
            row["motion_mps"] = glm::length(S.motionEarth);
            row["motion_bearing_deg"] = glm::degrees(std::atan2(glm::dot(S.motionEarth, dE), glm::dot(S.motionEarth, dN)));
            row["shear_bearing_deg"] = row["motion_bearing_deg"];
            row["strength"] = S.intensity01;
            return row;
        };
        // `storms tornado [spout=1] [dist_km=10] [alt=300] [el=8]`: the next tornado (waterspout) of the storms alive now
        // whose spot is in daylight, time set to 35% through it, the observer dist_km away looking at it.
        if (lower(pos(0)) == "tornado")
        {
            if (!stormCatalog) fail("storms tornado: no catalog");
            if (c.has("draw"))   // `storms tornado draw=0|1`: hide / show the funnels (an A/B of what shows through them)
            {
                harnessTornadoHidden_ = c.num("draw", 1.0) <= 0.0;
                r["message"] = harnessTornadoHidden_ ? "tornadoes hidden" : "tornadoes drawn";
                return Status::Done;
            }
            const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
            // (The storms alive now and over the next 12 h: a supercell is a few percent of storms. Each step's list is
            // used at once: the next stormsAt call evicts bins outside its own window.)
            const bool wantSpout = c.num("spout", 0.0) > 0.0;
            const glm::dvec3 si0 = sunDirEciAt(tNow);
            TornadoNow best;
            double bestT = 1e300;
            for (int k = 0; k <= 24 && bestT > 1e299; ++k)
            {
                std::vector<const wx::Storm *> v;
                stormCatalog->stormsAt(tNow + 1800.0 * k, v);
                for (const wx::Storm *S : v)
                {
                    TornadoNow T;
                    if (!tornadoOf(*S, tNow, T) || T.spout != wantSpout || T.t1 < tNow) continue;
                    const double tm = std::max(tNow, T.t0 + 0.35 * (T.t1 - T.t0));
                    tornadoOf(*S, tm, T);
                    const double phm = cloudDriftRate * (tm - kCloudDriftEpochS) + cloudDriftPhaseOffset;
                    const glm::dvec3 md = T.mapDir;
                    const glm::dvec3 te(md.x * std::cos(phm) + md.y * std::sin(phm), -md.x * std::sin(phm) + md.y * std::cos(phm), md.z);
                    const glm::dvec3 si = sunDirEciAt(tm);
                    const double g = earthRotationAngle(tm);
                    const glm::dvec3 se(si.x * std::cos(g) + si.y * std::sin(g), -si.x * std::sin(g) + si.y * std::cos(g), si.z);
                    if (glm::dot(glm::normalize(se), te) < std::sin(glm::radians(15.0))) continue;
                    if (wantSpout && oceanFraction(std::asin(std::clamp(te.z, -1.0, 1.0)), std::atan2(te.y, te.x), 3000.0, 1) < 0.5f) continue;
                    if (tm < bestT) { bestT = tm; best = T; best.earthDir = te; }
                }
            }
            (void)si0;
            if (bestT > 1e299) fail("storms tornado: none in daylight in the next 12 h");
            {
                const double days = std::floor(bestT / 86400.0);
                simDayJ2000 = (int64_t)days;
                simSecInDay = bestT - days * 86400.0;
            }
            const glm::dvec3 te = best.earthDir;
            const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), te)), north = glm::cross(te, east);
            // Default: from the inflow side (away from the forward flank's rain), else az_from.
            double bDef;
            {
                const double tB = (double)simDayJ2000 * 86400.0 + simSecInDay;
                const double phb = cloudDriftRate * (tB - kCloudDriftEpochS) + cloudDriftPhaseOffset;
                const glm::dvec3 u = best.upwindMap;
                const glm::dvec3 ue(u.x * std::cos(phb) + u.y * std::sin(phb), -u.x * std::sin(phb) + u.y * std::cos(phb), u.z);
                bDef = std::atan2(glm::dot(ue, east), glm::dot(ue, north));
            }
            const double b = c.has("az_from") ? glm::radians(c.num("az_from", 0.0)) : bDef;
            const double ang = c.num("dist_km", 10.0) * 1000.0 / 6371000.0;
            const glm::dvec3 oe = glm::normalize(te * std::cos(ang) + (east * std::sin(b) + north * std::cos(b)) * std::sin(ang));
            if (followActive) stopFollow();
            camSetEyeDir(oe);
            obsHeightOffset = std::max(0.0f, (float)c.num("alt", 300.0));
            obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
            const glm::dvec3 oEast = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), oe)), oNorth = glm::cross(oe, oEast);
            const glm::dvec3 to3 = te - oe * glm::dot(te, oe);
            const double az = glm::degrees(std::atan2(glm::dot(to3, oEast), glm::dot(to3, oNorth)));
            aimCameraAzEl((float)az, (float)c.num("el", 8.0));
            cv2HistoryValid = false;
            for (double &bb : cv2WxBakedT) bb = -1e30;
            r["tornado"] = {{"storm_id", std::to_string(best.stormId)}, {"spout", best.spout}, {"radius_m", best.r0},
                            {"start_j2000", best.t0}, {"dur_s", best.t1 - best.t0},
                            {"lat_deg", glm::degrees(std::asin(std::clamp(te.z, -1.0, 1.0)))},
                            {"lon_deg", glm::degrees(std::atan2(te.y, te.x))}};
            r["message"] = std::string(best.spout ? "waterspout" : "tornado") + " in view, az " + std::to_string((int)az);
            return Status::Done;
        }
        // `storms cyclones`: every tropical cyclone alive now; `storms season basin=<0-5> year=<y>`: a basin's season.
        if (lower(pos(0)) == "cyclones")
        {
            json rows = json::array();
            for (const wx::CycloneState &S : stormCyclonesNow) rows.push_back(cycloneRow(S));
            r["cyclones"] = rows;
            r["message"] = std::to_string(rows.size()) + " tropical cyclones";
            return Status::Done;
        }
        if (lower(pos(0)) == "season")
        {
            json rows = json::array();
            if (stormCatalog)
            {
                std::vector<const wx::Cyclone *> v;
                stormCatalog->cycloneSeason((int)c.num("basin", 0.0), (int)c.num("year", 2036.0), v);
                for (const wx::Cyclone *C : v)
                {
                    const double secs = C->t0 + 0.5 * 86400.0 - 2000.0 * 0.0;
                    rows.push_back({{"id", std::to_string(C->id)}, {"name", C->name}, {"genesis_j2000_s", C->t0},
                                    {"genesis_day", secs / 86400.0}, {"life_h", C->life / 3600.0},
                                    {"peak_mps", C->vPeak}, {"peak_category", C->vPeak >= 70 ? 5 : C->vPeak >= 58 ? 4
                                        : C->vPeak >= 50 ? 3 : C->vPeak >= 43 ? 2 : C->vPeak >= 33 ? 1 : C->vPeak >= 17.5 ? 0 : -1}});
                    if (c.num("track", 0.0) > 0.5)
                    {   // every 6 h: [lat, lon, vmax m/s, over land]
                        json tr = json::array();
                        for (size_t i = 0; i < C->track.size(); i += 6)
                        {
                            const glm::dvec3 &p = C->track[i];
                            tr.push_back({std::round(glm::degrees(std::asin(std::clamp(p.z, -1.0, 1.0))) * 100.0) / 100.0,
                                          std::round(glm::degrees(std::atan2(p.y, p.x)) * 100.0) / 100.0,
                                          std::round(C->vmax[i] * 10.0f) / 10.0f, (int)C->overLand[i]});
                        }
                        rows.back()["track"] = tr;
                    }
                }
            }
            r["season"] = rows;
            r["message"] = std::to_string(rows.size()) + " systems";
            return Status::Done;
        }
        // `storms list [kind=] [n=20] [range_km=]`: the storms (not towers) alive or lingering, nearest first.
        if (lower(pos(0)) == "list")
        {
            json rows = json::array();
            if (stormCatalog)
            {
                std::vector<const wx::Storm *> v;
                stormCatalog->stormsAt((double)simDayJ2000 * 86400.0 + simSecInDay, v);
                const std::string want = lower(c.str("kind"));
                std::vector<json> all;
                for (const wx::Storm *S : v)
                {
                    json row = stormRow(*S);
                    if (!want.empty() && lower(row["kind"].get<std::string>()).find(want) == std::string::npos) continue;
                    if (row["dist_km"].get<double>() > c.num("range_km", 1e9)) continue;
                    all.push_back(row);
                }
                std::sort(all.begin(), all.end(), [](const json &a, const json &b) {
                    return a["dist_km"].get<double>() < b["dist_km"].get<double>();
                });
                for (size_t i = 0; i < all.size() && (int)i < (int)c.num("n", 20.0); ++i) rows.push_back(all[i]);
            }
            r["storms"] = rows;
            r["message"] = std::to_string(rows.size()) + " storms";
            return Status::Done;
        }
        if (lower(pos(0)) == "go")
        {
            json near;
            if (c.has("cyclone"))
            {
                // `storms go cyclone=<name|id|strongest>`: that tropical cyclone's centre (az_from= the bearing to stand).
                const std::string want = lower(c.str("cyclone"));
                for (const wx::CycloneState &S : stormCyclonesNow)
                    if (want == "strongest" || lower(S.c->name) == want || std::to_string(S.c->id) == want)
                    {
                        near = json::array({cycloneRow(S)});
                        break;
                    }
                if (near.is_null()) fail("storms go: no tropical cyclone '" + c.str("cyclone") + "' alive now");
                // day=1: first move the clock (within +-12 h) to its local noon; the caller then `wait`s a few frames
                // and goes to it again (it moved meanwhile).
                if (c.num("day", 0.0) > 0.5)
                    for (const wx::CycloneState &S : stormCyclonesNow)
                        if (std::to_string(S.c->id) == near[0]["cyclone_id"].get<std::string>())
                        {
                            const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
                            const glm::dvec3 si = sunDirEciAt(t);
                            const double g = earthRotationAngle(t);
                            const double lonS = std::atan2(-si.x * std::sin(g) + si.y * std::cos(g), si.x * std::cos(g) + si.y * std::sin(g));
                            const glm::dvec3 e = S.c->earthAt(t);
                            double dl = lonS - std::atan2(e.y, e.x);
                            dl -= 2.0 * glm::pi<double>() * std::floor((dl + glm::pi<double>()) / (2.0 * glm::pi<double>()));
                            const double tn = t + dl / 7.2921159e-5;
                            simDayJ2000 = (int64_t)std::floor(tn / 86400.0);
                            simSecInDay = tn - (double)simDayJ2000 * 86400.0;
                            cv2HistoryValid = false;
                            r["message"] = "clock moved " + std::to_string(dl / 7.2921159e-5 / 3600.0) + " h to its local noon";
                            return Status::Done;
                        }
            }
            else if (c.has("storm"))
            {
                // `storms go storm=<id>`: that storm's centre (alive or lingering), whatever its towers are doing.
                const wx::Storm *S = stormCatalog ? stormCatalog->find(std::stoull(c.str("storm"))) : nullptr;
                if (!S) fail("storms go: storm " + c.str("storm") + " not cached");
                near = json::array({stormRow(*S)});
            }
            else
            near = stormNearestJson((c.has("kind") || c.has("day")) ? 4000 : 64, (float)c.num("min_strength", 0.6),
                                         (float)c.num("range_km", 6000.0), true);
            // kind=squall|mcs|supercell|multicell|air: only towers of storms of that kind; day=1: in sunlight (Sun > 20 deg).
            if ((c.has("kind") || c.has("day")) && near.is_array() && !c.has("storm"))
            {
                const std::string want = lower(c.str("kind"));
                const double minSun = c.num("day", 0.0) > 0.0 ? 20.0 : -90.0;
                json keep = json::array();
                for (const json &row : near)
                {
                    const std::string kd = lower(row.value("kind", std::string()));
                    if (!want.empty() && kd.find(want) == std::string::npos) continue;
                    if (row.value("sun_el_deg", 0.0) < minSun) continue;
                    keep.push_back(row);
                }
                near = keep;
            }
            const int k = (int)c.num("k", 0.0);
            if (!near.is_array() || k < 0 || k >= (int)near.size())
                fail("storms go: no anvil-reaching tower in range (" + std::to_string(near.is_array() ? near.size() : 0) + " found)");
            const json &t = near[(size_t)k];
            const double tl = glm::radians(t.at("lat_deg").get<double>()), to = glm::radians(t.at("lon_deg").get<double>());
            const glm::dvec3 te(std::cos(tl) * std::cos(to), std::cos(tl) * std::sin(to), std::sin(tl));
            const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), te));
            const glm::dvec3 north = glm::cross(te, east);
            // Upwind of it (the anvil blows away from the observer), unless az_from= gives the bearing to stand at.
            const double b = c.has("az_from") ? glm::radians(c.num("az_from", 0.0))
                                              : glm::radians(t.at("shear_bearing_deg").get<double>()) + glm::pi<double>();
            const double ang = c.num("dist_km", 60.0) * 1000.0 / 6371000.0;
            const glm::dvec3 oe = glm::normalize(te * std::cos(ang) + (east * std::sin(b) + north * std::cos(b)) * std::sin(ang));
            if (followActive)
                stopFollow();
            camSetEyeDir(oe);
            obsHeightOffset = std::max(0.0f, (float)c.num("alt", 1500.0));
            obsTerrainH = cpuTerrainHeightM(obsLatDeg, obsLonDeg);
            // Bearing from the observer to the tower (degrees from north, east positive).
            const glm::dvec3 oEast = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), oe)), oNorth = glm::cross(oe, oEast);
            const glm::dvec3 to3 = te - oe * glm::dot(te, oe);
            const double az = glm::degrees(std::atan2(glm::dot(to3, oEast), glm::dot(to3, oNorth)));
            aimCameraAzEl((float)az, (float)c.num("el", 6.0));
            cv2HistoryValid = false;
            r["tower"] = t;
            r["observer"] = {{"lat_deg", obsLatDeg}, {"lon_deg", obsLonDeg}, {"alt_m", obsHeightOffset}, {"az_deg", az}};
            char buf[200];
            snprintf(buf, sizeof(buf), "tower %d: %.1f km off, strength %.2f; observer %.3f, %.3f at %.0f m looking %.0f deg",
                     k, c.num("dist_km", 60.0), t.at("strength").get<double>(), obsLatDeg, obsLonDeg, obsHeightOffset, az);
            r["message"] = buf;
            return Status::Done;
        }
        r = harnessStateJson()["weather"];
        r["message"] = std::to_string(stormStats.towers) + " towers, " + std::to_string(stormStats.bins) + " bins, "
                     + std::to_string(stormStats.cpuMs).substr(0, 5) + " ms";
        return Status::Done;
    }();

    // ── lightning: the flashes in progress (the previous frame's list, cloud_lightning.glsl) ──
    if (n == "lightning") return SAT_OWN
    {
        // `lightning spawn kind=cg|ic|spider|sprite dist_km= az= [seed=] [base_m=1500] [top_m=10000] [ground_km=4]
        // [ground_az=<az + 90>] [dur=]`: a flash placed by hand (SatelliteSimLightning.cpp). base_m / top_m are above
        // the eye's ground.
        if (lower(pos(0)) == "thunder")
            return harnessThunder(a); // the sound sources' log and simulator (SatelliteSimAmbience.cpp)
        if (lower(pos(0)) == "spawn")
        {
            const std::string k = lower(c.str("kind").empty() ? std::string("cg") : c.str("kind"));
            const int kind = k == "ic" ? 0 : k == "sprite" ? 2 : k == "spider" ? 3 : 1;
            const double dist = c.num("dist_km", 10.0) * 1000.0, az = glm::radians(c.num("az", (double)camera.azDeg));
            const float gnd0 = terrainFrameMapped ? terrainFrameMapped[1] : obsTerrainH;
            const float base = gnd0 + (float)c.num("base_m", 1500.0), top = gnd0 + (float)c.num("top_m", 10000.0);
            const double gOff = c.num("ground_km", 4.0) * 1000.0;
            const double gAz = glm::radians(c.num("ground_az", glm::degrees(az) + 90.0));
            const float ground = terrainFrameMapped ? terrainFrameMapped[1] : obsTerrainH;
            const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
            const glm::dvec3 E = glm::normalize(glm::cross(glm::dvec3(0.0, 0.0, 1.0), up)), N = glm::cross(up, E);
            auto at = [&](double e, double nn, double h) {
                return glm::normalize(up * 6371000.0 + E * e + N * nn) * (6371000.0 + h);
            };
            const double oe = dist * std::sin(az), on = dist * std::cos(az);
            const double oAlt = kind == 2 ? 75000.0 : kind == 3 ? base - 150.0
                              : kind == 0 ? base + 0.5 * (top - base) : base + 0.35 * (top - base);
            InjectedFlash q;
            q.id = 0xF0000000u | (++boltInjectSerial_);
            q.seed = (uint32_t)c.num("seed", (double)(boltInjectSerial_ * 2654435761u % 100000u));
            q.kind = kind;
            // (Snapped to what a float direction + altitude holds, the flash list's own form: the record the channel is
            // built from is then the same bits from wherever it is looked at.)
            auto snap = [](const glm::dvec3 &p) {
                const glm::vec3 d = glm::vec3(glm::normalize(p));
                const float h = (float)(glm::length(p) - 6371000.0);
                return glm::normalize(glm::dvec3(d)) * (6371000.0 + (double)h);
            };
            q.origin = snap(at(oe, on, oAlt));
            q.ground = kind == 1 ? snap(at(oe + gOff * std::sin(gAz), on + gOff * std::cos(gAz), ground)) : q.origin;
            q.base = base;
            q.top = top;
            q.strength = 0.8f;
            q.dur = (float)c.num("dur", kind == 1 ? 0.6 : 0.8);
            q.startS = (double)simDayJ2000 * 86400.0 + simSecInDay;
            boltInjected_.push_back(q);
            r["id"] = q.id;
            r["message"] = "spawned kind " + std::to_string(kind) + " at " + std::to_string(dist / 1000.0) + " km";
            return Status::Done;
        }
        // `lightning check [off]`: every fitted tree's vertices are measured once more against the drawn ground
        // (bolt_ground.comp); `trees` then carries check_min_clear_m / check_tip_m (fit 4).
        if (lower(pos(0)) == "check")
        {
            boltCheckAll_ = lower(pos(1)) != "off";
            r["check"] = boltCheckAll_;
            r["message"] = boltCheckAll_ ? "fitted trees are measured against the drawn ground" : "check off";
            return Status::Done;
        }
        // `lightning ground [level=] [line=] [point=] [rain=]`: the flashes' light on the ground (boltGroundTune), live.
        if (lower(pos(0)) == "ground")
        {
            BoltGroundTune &g = boltGroundTune;
            g.level = (float)c.num("level", g.level);
            g.lineI = (float)c.num("line", g.lineI);
            g.pointI = (float)c.num("point", g.pointI);
            g.rainPerKm = (float)c.num("rain", g.rainPerKm);
            r["level"] = g.level;
            r["line"] = g.lineI;
            r["point"] = g.pointI;
            r["rain"] = g.rainPerKm;
            r["message"] = "lightning ground level " + std::to_string(g.level);
            return Status::Done;
        }
        // `lightning color [gain=] [core=r,g,b] ...`: the stroke's colours (boltColourTune; `gain` is the setting
        // "Lightning glow colour", clouds_v2.lightning_colour), live. Colours are hues: the host sets their luminance.
        if (lower(pos(0)) == "color" || lower(pos(0)) == "colour")
        {
            BoltColourTune &t = boltColourTune;
            if (c.num("reset", 0.0) > 0.5)
                t = BoltColourTune{};
            auto rgb = [&](const char *k, glm::vec3 &v) {
                if (!c.has(k))
                    return;
                double x = 0.0, y = 0.0, z = 0.0;
                if (sscanf(c.str(k).c_str(), "%lf,%lf,%lf", &x, &y, &z) != 3)
                    throw std::runtime_error(std::string("lightning color: ") + k + "=r,g,b");
                v = glm::vec3((float)x, (float)y, (float)z);
            };
            cv2LightningColour = (float)c.num("gain", cv2LightningColour);
            rgb("core", t.core);
            rgb("sheath", t.sheath);
            rgb("glow", t.glow);
            rgb("wet", t.glowWet);
            rgb("air", t.air);
            rgb("cloud", t.cloud);
            t.sheathShare = (float)c.num("sheath_share", t.sheathShare);
            t.sheathOrder = (float)c.num("sheath_order", t.sheathOrder);
            t.sheathLeader = (float)c.num("sheath_leader", t.sheathLeader);
            t.sheathM = (float)c.num("sheath_m", t.sheathM);
            t.sheathTaper = (float)c.num("sheath_taper", t.sheathTaper);
            t.glowShare = (float)c.num("glow_share", t.glowShare);
            t.wetShare = (float)c.num("wet_share", t.wetShare);
            t.wetWide = (float)c.num("wet_wide", t.wetWide);
            t.wetFloor = (float)c.num("wet_floor", t.wetFloor);
            t.wetGain = (float)c.num("wet_gain", t.wetGain);
            // (knock=<bits>: the channel draw's knockouts, SatelliteSimLightning.cpp g_boltKnock; 0 = shipped)
            extern int g_boltKnock;
            g_boltKnock = (int)c.num("knock", (double)g_boltKnock);
            r["knock"] = g_boltKnock;
            auto arr = [](const glm::vec3 &v) { return json::array({v.x, v.y, v.z}); };
            const GpuBoltColour G = boltColourFill();
            r["gain"] = cv2LightningColour;
            r["core"] = arr(t.core);
            r["sheath"] = arr(t.sheath);
            r["sheath_share"] = t.sheathShare;
            r["sheath_order"] = t.sheathOrder;
            r["sheath_leader"] = t.sheathLeader;
            r["sheath_m"] = t.sheathM;
            r["sheath_taper"] = t.sheathTaper;
            r["glow"] = arr(t.glow);
            r["glow_share"] = t.glowShare;
            r["wet"] = arr(t.glowWet);
            r["wet_share"] = t.wetShare;
            r["wet_wide"] = t.wetWide;
            r["wet_floor"] = t.wetFloor;
            r["wet_gain"] = t.wetGain;
            r["air"] = arr(t.air);
            r["cloud"] = arr(t.cloud);
            // What the shaders take (BoltColour): the hues at the luminance of the colours they replace, mixed by the gain.
            r["gpu"] = {{"core", arr(glm::vec3(G.core))}, {"halo", arr(glm::vec3(G.halo))}, {"sheath", arr(glm::vec3(G.sheath))},
                        {"glow", arr(glm::vec3(G.glow))}, {"glow_wet", arr(glm::vec3(G.glowWet))}, {"air", arr(glm::vec3(G.air))},
                        {"cloud", arr(glm::vec3(G.cloud))}};
            r["message"] = "stroke colour tunables";
            return Status::Done;
        }
        // `lightning light [side=] [single=] [src_m=] [level=] [ncap=]`: the flash light's tunables (boltLightTune), live;
        // `e_side=` `e_single=` `e_skin_m=` `e_level=`: the engine lights' (engineVolTune).
        if (lower(pos(0)) == "light")
        {
            boltLightTune.x = (float)c.num("side", boltLightTune.x);
            boltLightTune.y = (float)c.num("single", boltLightTune.y);
            boltLightTune.z = (float)c.num("src_m", boltLightTune.z);
            boltLightTune.w = (float)c.num("level", boltLightTune.w);
            boltLightNCap = (float)c.num("ncap", boltLightNCap);
            // (the engine lights' own: engineVolTune, launches.md "Rocket light through the light volume")
            engineVolTune.x = (float)c.num("e_side", engineVolTune.x);
            engineVolTune.y = (float)c.num("e_single", engineVolTune.y);
            engineVolTune.z = (float)c.num("e_skin_m", engineVolTune.z);
            engineVolTune.w = (float)c.num("e_level", engineVolTune.w);
            // (a view: engine light e_od_light's cloud depth to the pixel's cloud >= e_od, green; 0 = off)
            engineVolDebug.x = (float)c.num("e_od", engineVolDebug.x);
            if (c.has("e_view"))   // (a grey of one of the cloud term's inputs in place of the lights: lightning.frag; 0 = off)
                engineVolDebug.x = -(float)c.num("e_view", 0.0);
            engineVolDebug.y = (float)c.num("e_od_light", (c.has("e_od") || c.has("e_view")) ? -1.0 : (double)engineVolDebug.y);   // (-1 = the strongest)
            if (c.has("side"))   // (the bakes hold the side escape in N: bake again)
                for (BoltLightSlot &sl : boltLightSlots_)
                    sl.baked = false;
            r["ncap"] = boltLightNCap;
            r["side"] = boltLightTune.x;
            r["single"] = boltLightTune.y;
            r["src_m"] = boltLightTune.z;
            r["level"] = boltLightTune.w;
            r["e_side"] = engineVolTune.x;
            r["e_single"] = engineVolTune.y;
            r["e_skin_m"] = engineVolTune.z;
            r["e_level"] = engineVolTune.w;
            r["message"] = "flash light tunables";
            return Status::Done;
        }
        // `lightning rebuild`: drop the cached trees; each flash on the list is built again from its record, where the
        // eye is now (the same tree: the determinism check).
        if (lower(pos(0)) == "rebuild")
        {
            r["dropped"] = boltTrees_.size();
            boltTrees_.clear();
            r["message"] = "trees dropped: rebuilt from the flash list next frame";
            return Status::Done;
        }
        // `lightning stats on|off|reset` / `lightning stats [name] [rows=0]`: every flash the list showed since `on`
        // (or `reset`), counted once: by kind, by storm (the storm whose tower stands nearest the flash's origin), a
        // minute of sim time each; the budgets' high-water marks. With a name the rows go to
        // captures/<name>.boltstats.json (id, kind, start, storm, where, lit time, a ground stroke's descent on screen).
        // `lightning goto id=<id> [at=0.062]`: sim time to that counted flash's start + `at` s (0.05 = its first
        // return stroke), for a paused look at one stroke.
        // `lightning map [minutes=5] [range=<km>] [rows=0] [open=1]`: the strike map (the radar's lightning marks: every
        // flash the list showed, kept always): counts by kind, by distance from the nearest tower and by the radar's rain
        // under each point (weather.md "The strike map"). open=1 opens the Weather window's radar (range= sets its
        // radius) so a later `capture ... ui=on` shows the marks; the rain needs a radar frame (a second after open).
        if (lower(pos(0)) == "map")
        {
            if (c.num("open", 0.0) > 0.5)
            {
                wxChrome.open = true;
                uiVisible = true;
                wxTab = 0;
                wxShowStrikes = true;
                if (c.has("range"))
                {
                    const double km = c.num("range", 150.0);
                    wxRangeIdx = km <= 90.0 ? 0 : km <= 250.0 ? 1 : 2;
                }
            }
            if (c.has("strikes"))
                wxShowStrikes = c.num("strikes", 1.0) != 0.0;
            if (c.num("clear", 0.0) > 0.5)
            {
                // (Forget every mark, so a variant run over the same sim time marks its own flashes.)
                strikeRing_.clear();
                strikeSeen_.clear();
                strikeSinceS_ = (double)simDayJ2000 * 86400.0 + simSecInDay;
            }
            r = strikeMapJson(c.num("minutes", 5.0), c.num("range", -1.0), (int)c.num("rows", 0.0));
            return Status::Done;
        }
        if (lower(pos(0)) == "goto")
        {
            // sync=1 (with id=, time held): the flash is on the list now, so its age is exact (a held clock: the list's
            // frame and this one are the same moment): shift sim time so the age is `at`. After a coarse goto and a few
            // frames; a counted start is a frame's step uncertain.
            if (c.num("sync", 0.0) > 0.5)
            {
                const uint32_t want = (uint32_t)c.num("id", 0.0);
                const uint32_t *hdr = (const uint32_t *)cv2FlashMapped;
                const float *f = cv2FlashMapped ? (const float *)((const char *)cv2FlashMapped + 16) : nullptr;
                const uint32_t cnt = cv2FlashMapped ? std::min(hdr[0], kCv2FlashMax) : 0u;
                for (uint32_t i = 0; i < cnt; ++i)
                {
                    uint32_t id;
                    std::memcpy(&id, &f[i * kCv2FlashFloats + 8], 4);
                    if (id != want)
                        continue;
                    const double age = (double)f[i * kCv2FlashFloats + 10];
                    const double tt = (double)simDayJ2000 * 86400.0 + simSecInDay + (c.num("at", 0.062) - age);
                    simDayJ2000 = (int64_t)std::floor(tt / 86400.0);
                    simSecInDay = tt - (double)simDayJ2000 * 86400.0;
                    r["age_was_s"] = age;
                    r["message"] = "synced: the flash's age was " + std::to_string(age) + " s";
                    return Status::Done;
                }
                fail("lightning goto sync: that flash is not on the list now (goto t= first, hold time, wait a few frames)");
            }
            // (t=<start_s>: a row's own start, J2000 s, from a saved file: the counts may have been reset since.)
            double t0 = c.num("t", -1.0);
            if (t0 < 0.0)
            {
                const auto it = boltStats_.find((uint32_t)c.num("id", 0.0));
                if (it == boltStats_.end())
                    fail("lightning goto: no counted flash with that id (lightning stats on, let time run, then goto; or t=<start_s>)");
                t0 = it->second.startS;
            }
            const double tt = t0 + c.num("at", 0.062);
            simDayJ2000 = (int64_t)std::floor(tt / 86400.0);
            simSecInDay = tt - (double)simDayJ2000 * 86400.0;
            r["message"] = "sim time at a flash's start + " + std::to_string(c.num("at", 0.062)) + " s";
            return Status::Done;
        }
        if (lower(pos(0)) == "stats")
        {
            const std::string sub = lower(pos(1));
            if (sub == "on" || sub == "reset" || sub == "off")
            {
                boltStatsOn_ = sub != "off";
                if (sub != "off")
                {
                    boltStats_.clear();
                    boltStatsLast_ = -1.0;
                    boltStatsSimS_ = 0.0;
                    boltStatsFrames_ = boltStatsCapFrames_ = boltStatsSegDropFrames_ = 0;
                    boltStatsChanFrames_ = 0;
                    boltStatsMaxList_ = boltStatsMaxSegs_ = boltStatsMaxWants_ = boltStatsMaxThunder_ = 0;
                }
                r["on"] = boltStatsOn_;
                r["message"] = boltStatsOn_ ? "counting flashes" : "lightning stats off (the rows are kept until the next on)";
                return Status::Done;
            }
            static const char *kKinds[4] = {"in_cloud", "cloud_to_ground", "sprite", "spider"};
            const double minutes = std::max(boltStatsSimS_, 1e-6) / 60.0;
            struct Acc { int n[4] = {0, 0, 0, 0}; int stormKind = -1; int cgOn = 0, cg200 = 0; double litS = 0.0; int litF = 0; };
            Acc tot;
            std::map<uint64_t, Acc> by;
            json rows = json::array();
            const bool wantRows = !pos(1).empty();
            const glm::dvec3 oe = glm::normalize(glm::dvec3(obsDir));
            for (const auto &kv : boltStats_)
            {
                const BoltStat &s = kv.second;
                const int k = std::clamp(s.kind, 0, 3);
                Acc &a = by[s.stormId];
                a.stormKind = s.stormKind;
                for (Acc *q : {&tot, &a})
                {
                    ++q->n[k];
                    if (k == 1)
                    {
                        q->cgOn += s.trunkPx > 0.0f ? 1 : 0;
                        q->cg200 += s.trunkPx >= 200.0f ? 1 : 0;
                        q->litS += (double)s.litS;
                        q->litF += s.litFrames;
                    }
                }
                if (wantRows)
                {
                    const glm::dvec3 od = glm::normalize(s.originEcef), gd = glm::normalize(s.groundEcef);
                    rows.push_back({{"id", s.id}, {"kind", kKinds[k]}, {"start_s", s.startS}, {"start_utc", isoFromJ2000(s.startS)},
                                    {"dur_s", s.dur}, {"strength", s.strength}, {"base_m", s.base}, {"top_m", s.top},
                                    {"storm_id", std::to_string(s.stormId)},
                                    {"storm_kind", s.stormKind < 0 ? "none" : wx::stormKindName((wx::StormKind)s.stormKind)},
                                    {"tower_km", s.towerKm}, {"first_dist_km", s.distKm},
                                    {"lat_deg", glm::degrees(std::asin(std::clamp(od.z, -1.0, 1.0)))},
                                    {"lon_deg", glm::degrees(std::atan2(od.y, od.x))},
                                    {"ground_lat_deg", glm::degrees(std::asin(std::clamp(gd.z, -1.0, 1.0)))},
                                    {"ground_lon_deg", glm::degrees(std::atan2(gd.y, gd.x))},
                                    {"ground_eye_km", std::acos(std::clamp(glm::dot(gd, oe), -1.0, 1.0)) * 6371.0},
                                    {"frames", s.frames}, {"lit_frames", s.litFrames}, {"lit_s", s.litS}, {"peak", s.peakI},
                                    {"trunk_px", s.trunkPx}, {"trunk_px_unclipped", s.trunkPxAll}});
                }
            }
            auto accJson = [&](const Acc &a) {
                const int n = a.n[0] + a.n[1] + a.n[3];
                json j = {{"flashes", n}, {"in_cloud", a.n[0]}, {"cloud_to_ground", a.n[1]}, {"spider", a.n[3]}, {"sprites", a.n[2]},
                          {"per_min", n / minutes}, {"cg_per_min", a.n[1] / minutes},
                          {"cg_share", n > 0 ? (double)a.n[1] / n : 0.0},
                          {"cg_in_frame", a.cgOn}, {"cg_in_frame_200px", a.cg200}, {"cg_in_frame_200px_per_min", a.cg200 / minutes},
                          {"cg_lit_s_mean", a.n[1] > 0 ? a.litS / a.n[1] : 0.0},
                          {"cg_lit_frames_mean", a.n[1] > 0 ? (double)a.litF / a.n[1] : 0.0}};
                return j;
            };
            json storms = json::array();
            for (const auto &kv : by)
            {
                json j = accJson(kv.second);
                j["storm_id"] = std::to_string(kv.first);
                j["storm_kind"] = kv.second.stormKind < 0 ? "none" : wx::stormKindName((wx::StormKind)kv.second.stormKind);
                storms.push_back(j);
            }
            std::sort(storms.begin(), storms.end(), [](const json &a, const json &b) {
                return a["flashes"].get<int>() > b["flashes"].get<int>();
            });
            if (storms.size() > 24)
                storms.erase(storms.begin() + 24, storms.end());
            r["on"] = boltStatsOn_;
            r["sim_s"] = boltStatsSimS_;
            r["frames"] = boltStatsFrames_;
            r["frames_channel"] = boltStatsChanFrames_;   // a channel lit >= 0.05 within 60 km drawn
            r["total"] = accJson(tot);
            r["storms"] = storms;
            r["storms_flashing"] = by.size();
            r["budget"] = {{"list_max", boltStatsMaxList_}, {"list_cap", kCv2FlashMax}, {"frames_at_cap", boltStatsCapFrames_},
                           {"segments_max", boltStatsMaxSegs_}, {"segments_cap", kBoltMaxSegs},
                           {"frames_segments_dropped", boltStatsSegDropFrames_},
                           {"light_emitters_max", boltStatsMaxWants_}, {"light_slots", kFvSlots},
                           {"thunder_sources_max", boltStatsMaxThunder_}, {"thunder_sources_cap", kThunderMaxSources}};
            if (wantRows)
            {
                const std::string path = harnessRunner_->capturePath(pos(1), ".boltstats.json");
                std::ofstream out(path);
                json doc = r;
                doc["rows"] = rows;
                out << doc.dump(1);
                r["file"] = path;
            }
            char buf[200];
            snprintf(buf, sizeof(buf), "%d flashes in %.1f sim s (%.1f / min), %d to ground", tot.n[0] + tot.n[1] + tot.n[3],
                     boltStatsSimS_, (tot.n[0] + tot.n[1] + tot.n[3]) / minutes, tot.n[1]);
            r["message"] = buf;
            return Status::Done;
        }
        json list = json::array();
        uint32_t cnt = 0;
        if (cv2FlashMapped)
        {
            const uint32_t *hdr = (const uint32_t *)cv2FlashMapped;
            const float *f = (const float *)((const char *)cv2FlashMapped + 16);
            cnt = std::min(hdr[0], kCv2FlashMax);
            for (uint32_t i = 0; i < cnt; ++i)
            {
                const float *e = f + i * kCv2FlashFloats;
                uint32_t id;
                std::memcpy(&id, &e[8], 4);
                const int kind = (int)(e[7] + 0.5f);
                static const char *kKinds[4] = {"in_cloud", "cloud_to_ground", "sprite", "spider"};
                auto tr = boltTrees_.find(id);
                list.push_back({{"id", id}, {"intensity", e[3]}, {"kind", kKinds[std::clamp(kind, 0, 3)]},
                                {"cloud_to_ground", kind == 1}, {"sprite", kind == 2},
                                {"age_s", e[10]}, {"dist_km", e[11] / 1000.0f}, {"base_m", e[12]}, {"top_m", e[13]},
                                {"strength", e[14]}, {"segments", tr == boltTrees_.end() ? 0 : (int)tr->second.segs.size()},
                                {"enu_m", {e[0], e[1], e[2] - (float)(6371000.0)}}});
            }
        }
        r["count"] = cnt;
        r["flashes"] = list;
        {
            // The sound sources (thunderStep): each flash's shell against the listener now.
            const double nowS = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const glm::dvec3 eye = thunderPrevValid_ ? thunderPrevEye_ : glm::dvec3(0.0);
            json src = json::array();
            size_t pending = 0;
            for (const ThunderSource &s : thunderSources_)
            {
                pending += s.heard ? 0 : 1;
                const double d = glm::length(s.origin - eye);
                src.push_back({{"id", s.id}, {"age_s", nowS - s.t0}, {"dist_km", d / 1000.0}, {"extent_km", s.extentM / 1000.0f},
                               {"arrives_in_s", std::min((d - s.extentM) / 343.0, soundDelayCapS()) - (nowS - s.t0)}, {"pieces", s.pts.size()},
                               {"heard", s.heard}, {"state", s.done ? "done" : s.passed ? "passed" : s.play >= 0.0 ? "playing" : "pending"},
                               {"played_m", s.play}});
            }
            r["thunder_sources"] = src;
            r["thunder_pending"] = pending;
            r["thunder_level"] = thunderLevelNow_;
        }
        r["thunder_rolls"] = thunderRolls_;
        r["thunder_strikes"] = thunderStrikes_;
        json trees = json::array();
        for (const auto &kv : boltTrees_)
        {
            const BoltTree &t = kv.second;
            int ord[4] = {0, 0, 0, 0};
            for (const BoltSegC &sg : t.segs)
                ++ord[(sg.packed >> 7) & 3u];
            // The tree as built (the same from every viewpoint: `hash`), its terrain fit, and a few of its vertices in
            // Earth-fixed metres (the main channel's ends and quarter points) for a comparison across runs.
            const bolt::Stats st = bolt::stats(t.tree);
            char hb[20], hf[20];
            snprintf(hb, sizeof(hb), "%016llx", (unsigned long long)t.hashBuilt);
            snprintf(hf, sizeof(hf), "%016llx", (unsigned long long)bolt::hashVerts(t.tree));
            json sample = json::array();
            for (const bolt::Path &pth : t.tree.paths)
            {
                if (pth.order != 0 || pth.count < 2)
                    continue;
                for (int k = 0; k <= 4; ++k)
                {
                    const glm::vec3 lp = t.tree.verts[pth.first + (size_t)(pth.count - 1) * (size_t)k / 4].p;
                    const glm::dvec3 w = t.originEcef + t.t1 * (double)lp.x + t.t2 * (double)lp.y + t.up * (double)lp.z;
                    sample.push_back({w.x, w.y, w.z});
                }
                if (sample.size() >= 15)
                    break;
            }
            trees.push_back({{"id", t.id}, {"kind", t.kind}, {"ground_local_m", {t.groundLocal.x, t.groundLocal.y, t.groundLocal.z}},
                             {"base_local_z_m", t.baseLocalZ}, {"segments_by_order", {ord[0], ord[1], ord[2], ord[3]}},
                             {"main_arc_m", t.mainArc}, {"max_arc_m", t.maxArc},
                             {"hash", hb}, {"hash_fitted", hf}, {"verts", st.verts}, {"paths_by_order", {st.paths[0], st.paths[1], st.paths[2], st.paths[3]}},
                             {"side_branches", st.sideBranches}, {"main_len_m", st.mainLen}, {"longest_straight_m", st.maxStraight},
                             {"draw_segments", t.draw.size()}, {"fit", t.fit}, {"fit_min_clear_m", t.fitMinClear},
                             {"fit_tip_move_m", t.fitTipMove}, {"check_min_clear_m", t.checkMinClear}, {"check_tip_m", t.checkTip},
                             {"origin_ecef_m", {t.originEcef.x, t.originEcef.y, t.originEcef.z}}, {"sample_ecef_m", sample}});
        }
        r["trees"] = trees;
        {
            // The flashes' light volumes (flash_volume.glsl): which emitters hold a slot, and the bakes so far.
            json slots = json::array();
            for (uint32_t k = 0; k < kFvSlots; ++k)
                if (boltLightSlots_[k].usedFrame + 1 >= boltFrame && boltLightSlots_[k].emitter >= 0)
                    slots.push_back({{"slot", k}, {"id", boltLightSlots_[k].flashId}, {"emitter", boltLightSlots_[k].emitter},
                                     {"baked", boltLightSlots_[k].baked}});
                else if (boltLightSlots_[k].engine != 0)   // an engine light's (`launch state` -> engine_light_volumes)
                    slots.push_back({{"slot", k}, {"engine", boltLightSlots_[k].engine}, {"baked", boltLightSlots_[k].baked}});
            r["light_slots"] = slots;
            r["light_bakes"] = fvBakes_;
            r["light_bakes_engine"] = fvEngineBakes_;
            r["light_steals"] = fvSteals_;
            r["light_jobs_this_frame"] = fvJobCount;
        }
        r["trees_built"] = boltTreesBuilt_;
        r["draw_rebuilds"] = boltDrawRebuilds_;
        r["drawn_flashes"] = boltFlashCount;
        r["drawn_segments"] = boltSegCount;
        r["message"] = std::to_string(cnt) + " flash(es) in progress";
        return Status::Done;
    }();

    // ── shader hot reload (clouds v2 march + resolve) ───────────────────────────
    if (n == "shaders") return SAT_OWN
    {
        if (lower(pos(0)) != "reload" || !ctx_)
            fail("shaders reload [march=<spv path>]");
        std::string stats;
        uint32_t wgX = 0, wgY = 0;
        const std::string wg = c.str("wg");
        if (!wg.empty() && sscanf(wg.c_str(), "%ux%u", &wgX, &wgY) != 2)
            fail("shaders reload: wg=<X>x<Y>");
        ctx_->capturePipelineStats = true;   // the statistics below need it; startup does not ask for it
        cv2StageSpv[0] = c.str("walk"); cv2StageSpv[1] = c.str("light"); cv2StageSpv[2] = c.str("shade");   // the staged march's
        const std::string err = reloadCloudsV2Shaders(*ctx_, c.str("march"), stats, wgX, wgY, c.str("resolve"), c.str("lightning"),
                                                        c.str("composite"), c.str("cdc"), c.str("far"));
        ctx_->capturePipelineStats = false;
        if (!err.empty())
            fail("shaders reload: " + err);
        r["stats"] = stats;
        if (c.has("weather"))
        {
            const std::string werr = reloadWeatherBake(*ctx_, c.str("weather"));
            if (!werr.empty())
                fail("shaders reload: weather: " + werr);
        }
        // (2026-10-29, perfhigh) The scene depth pass (depth=<spv>; depth= with an empty value: the shipped one), so its
        // variants interleave in one app like the cloud and sky passes'.
        if (c.has("depth"))
        {
            vkDeviceWaitIdle(ctx_->device);
            const std::string p = c.str("depth").empty() ? std::string("shaders/scene_depth.comp.spv") : c.str("depth");
            VkShaderModule mod = ctx_->loadShader(p);
            VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
            ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO};
            ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
            ci.stage.module = mod;
            ci.stage.pName = "main";
            ci.layout = sceneDepthPipeLayout;
            VkPipeline np = VK_NULL_HANDLE;
            const VkResult vr = vkCreateComputePipelines(ctx_->device, ctx_->pipelineCache, 1, &ci, nullptr, &np);
            vkDestroyShaderModule(ctx_->device, mod, nullptr);
            if (vr != VK_SUCCESS)
                fail("shaders reload: depth: pipeline creation failed");
            vkDestroyPipeline(ctx_->device, sceneDepthPipeline, nullptr);
            sceneDepthPipeline = np;
        }
        // (2026-11-23, wave c24) The lightning draw (lightning.frag: the strokes, the flashes' light on the cloud, the
        // engine lights; bolt=<spv>, bolt= with an empty value: the shipped one), so its variants interleave in one app.
        if (c.has("bolt") && boltPipeline)
        {
            vkDeviceWaitIdle(ctx_->device);
            boltFragSpvOverride = c.str("bolt");
            vkDestroyPipeline(ctx_->device, boltPipeline, nullptr);
            boltPipeline = VK_NULL_HANDLE;
            createLightningPipeline(*ctx_);
        }
        // (2026-11-15) The plume bricks' splat + march (plume_brick.comp; brick=<spv>, a bare reload: the shipped one).
        {
            vkDeviceWaitIdle(ctx_->device);
            const std::string berr = buildPlumeBrickPipelines(*ctx_, c.str("brick"));
            if (!berr.empty())
                fail("shaders reload: brick: " + berr);
        }
        // (2026-11-16) The noctilucent cloud layer (nlc_shell.comp; nlc=<spv>, a bare reload: the shipped one).
        if (nlcPipeLayout)
        {
            const std::string nerr = buildNlcPipeline(*ctx_, c.str("nlc"));
            if (!nerr.empty())
                fail("shaders reload: nlc: " + nerr);
        }
        // (2026-12-21) The points mirrored in water (water_points.*: always the shipped ones).
        if (const std::string werr = buildWaterPointsPipelines(*ctx_); !werr.empty())
            fail("shaders reload: " + werr);
        if (const std::string lerr = buildWaterLandPipeline(*ctx_); !lerr.empty())
            fail("shaders reload: " + lerr);
        // (2026-11-17) The wildfire smoke layer (smoke_layer.comp; smoke_layer=<spv>, a bare reload: the shipped one).
        if (smokeLayerPipeLayout)
        {
            const std::string serr = buildSmokeLayerPipeline(*ctx_, c.str("smoke_layer"));
            if (!serr.empty())
                fail("shaders reload: smoke_layer: " + serr);
        }
        // (2026-12-01) The dispersed high-altitude plume shell (plume_shell.comp; plume_shell=<spv>, bare: shipped).
        if (plumeShellPipeLayout)
        {
            const std::string perr = buildPlumeShellPipeline(*ctx_, c.str("plume_shell"));
            if (!perr.empty())
                fail("shaders reload: plume_shell: " + perr);
        }
        // The sky pass (sky= / sky_taa= / sky_lite=), and back to the shipped SPVs on a bare reload after an override.
        // (sky_lite=, 2026-11-22: the SKY_LITE variant, rebuilt with the other sky pipelines.)
        if (!c.str("sky").empty() || !c.str("sky_taa").empty() || !c.str("sky_lite").empty() || !skyFragSpvOverride.empty() ||
            !skyTaaFragSpvOverride.empty() || !skyLiteFragSpvOverride.empty())
        {
            std::string skyStats;
            ctx_->capturePipelineStats = true;
            skyLiteFragSpvOverride = c.str("sky_lite");
            const std::string serr = reloadSkyShaders(*ctx_, c.str("sky"), c.str("sky_taa"), skyStats);
            ctx_->capturePipelineStats = false;
            if (!serr.empty())
                fail("shaders reload: sky: " + serr);
            r["sky_stats"] = skyStats;
        }
        r["message"] = "reloaded cloud_v2_march (wg " + std::to_string(cv2MarchWg[0]) + "x" + std::to_string(cv2MarchWg[1])
                     + ") / cloud_v2_resolve / cloud_v2_lightning / cloud_march" + (stats.empty() ? std::string() : ": " + stats);
        return Status::Done;
    }();

    // ── debug views ─────────────────────────────────────────────────────────────
    if (n == "debugview") return SAT_OWN
    {
        // Terrain debug views (sat_sky.frag, cloud.terrainDebugView). Not persisted.
        static const char *kViews[] = {"off", "normals", "detail", "steps", "albedo", "shadow", "rough", "elevzebra", "distzebra",
                                       "erosion",
                                       // 10+: the terrain LIGHTING term by term (linear radiance x100, see sat_sky.frag)
                                       "terms", "direct", "skyamb", "night", "moon", "aurora", "gates", "factors",
                                       "skyambraw", "suntint", "aofactors", "day", "nightmap", "geodot", "sunvis",
                                       // terrain v2: the night sky + moonlit sky on the albedo; the night map with its base removed
                                       "nightsky", "citylights",
                                       // solar parks (R panel coverage, G graded ground, B panel normal east)
                                       "solar",
                                       // launch pads (R the pad ground's cover, G the city exclusion, B lamps + floodlit share)
                                       "pads",
                                       // the sky's light on a horizontal face, cosine-weighted (x2), and skyambraw at x2: the table the ground reads
                                       "skyambhemi", "skyambraw10",
                                       // the cloud's vertical optical depth over the ground: log2(1 + tau) / 10
                                       "groundtau"};
        const int viewCount = (int)(sizeof(kViews) / sizeof(kViews[0]));
        const std::string v = lower(pos(0) == "terrain" ? pos(1) : pos(0));
        int idx = -1;
        for (int i = 0; i < viewCount; ++i)
            if (v == kViews[i])
                idx = i;
        // Ocean views (sat_sky.frag, 2026-09-30) sit at 40..45.
        static const char *kOceanViews[] = {"oceanrefl", "oceanfresnel", "oceanstate", "oceansurf", "oceannormal", "oceanshore",
                                            "cloudairsplit", "cloudtrans", "cloudrad", "cloudalpha", "oceanshadow", "beamground",
                                            "mwskymag"};
        for (int i = 0; i < 13; ++i)
            if (v == kOceanViews[i])
                idx = 40 + i;
        if (idx < 0 && !v.empty() && isdigit((unsigned char)v[0]))
            idx = (int)parseNum(v, "debugview");
        if (idx < 0 || (idx >= viewCount && (idx < 40 || idx > 52)))
            fail("debugview: off | normals | detail | steps | albedo | shadow | rough | elevzebra | distzebra | erosion | "
                 "terms | direct | skyamb | night | moon | aurora | gates | factors | skyambraw | suntint | aofactors | "
                 "day | nightmap | geodot | sunvis | nightsky | citylights | solar "
                 "(steps: blue = few march steps .. red = the budget; rough: R roughness, G rock, B snow; "
                 "zebras: stripes every 25 m of elevation / 100 m of distance; terms/direct/skyamb/night/moon/aurora: "
                 "the terrain light term by term as linear radiance x100, so a capture pixel reads the number; "
                 "sunvis: R = the Sun's disc clears this point's own horizon (0 = no direct sun reaches it), "
                 "G = its margin over that horizon, B = the horizon dip at this altitude)");
        terrainDebugView = idx;
        r["message"] = std::string("debug view ") + (idx < viewCount ? kViews[idx] : kOceanViews[idx - 40]);
        return Status::Done;
    }();

    // ── photo: the HQ photo (requestPhoto), saved as a capture ──────────────────
    // ── cine: the cinematic (review 17, Cinematic.h; `path key` edits the current shot's keys) ──────────
    if (n == "cine") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        auto shotJson = [&]()
        {
            json js = json::array();
            for (int i = 0; i < (int)cine_.shots.size(); ++i)
                js.push_back({{"index", i}, {"name", cine_.shots[i].name}, {"keys", cine_.shots[i].keys.size()},
                              {"duration_s", cine_.shots[i].duration()}, {"sim_rate", cine_.shots[i].simRate},
                              {"has_look", !cine_.shots[i].settings.is_null()}});
            return js;
        };
        if (sub == "new")
        {
            cineStop("new");
            cine_ = Cinematic{};
            if (!pos(1).empty())
                cine_.name = safeName(pos(1));
            cineShot_ = 0;
            cineKeys();
            r["message"] = "new cinematic " + cine_.name;
            return Status::Done;
        }
        if (sub == "name")
        {
            cine_.name = safeName(pos(1));
            r["message"] = "named " + cine_.name;
            return Status::Done;
        }
        if (sub == "shot")
        {
            const std::string what = lower(pos(1));
            if (what == "add")
            {
                CineShot ns;
                ns.name = pos(2).empty() ? "shot " + std::to_string(cine_.shots.size() + 1) : pos(2);
                ns.simStartValid = true;
                ns.simStart = (double)simDayJ2000 * 86400.0 + simSecInDay;
                cine_.shots.push_back(ns);
                cineShot_ = (int)cine_.shots.size() - 1;
            }
            else if (what == "del")
            {
                if (!cine_.shots.empty())
                    cine_.shots.erase(cine_.shots.begin() + std::clamp(cineShot_, 0, (int)cine_.shots.size() - 1));
                cineShot_ = std::max(0, cineShot_ - 1);
                cineKeys();
            }
            else if (what == "look")
            {
                cineKeys();
                cine_.shots[cineShot_].settings = lower(pos(2)) == "clear" ? json() : cineLookSettings();
                cine_.shots[cineShot_].hasDrift = lower(pos(2)) != "clear";
                cine_.shots[cineShot_].driftOffset = cloudDriftPhaseOffset;
                cine_.shots[cineShot_].driftRate = cloudDriftRate;
            }
            else if (what == "simrate")
            {
                cineKeys();
                cine_.shots[cineShot_].simRate = parseNum(pos(2), "cine shot simrate");
            }
            else if (what == "follow")
            {
                // The current shot rides with a satellite: `sel` = the selection, `off`, or a roster index.
                cineKeys();
                const std::string v = lower(pos(2));
                cine_.shots[cineShot_].followSat = v == "off" ? -1 : v == "sel" ? selectedSatIndex : (int)parseNum(v, "cine shot follow");
                if (cine_.shots[cineShot_].followSat >= 0)
                    startFollow(cine_.shots[cineShot_].followSat);
                if (cine_.shots[cineShot_].followSat >= 0 && !followActive)
                    fail("cine shot follow: that satellite has no geometry model");
            }
            else if (what == "ease")
            {
                cineKeys();
                cine_.shots[cineShot_].ease = std::clamp(parseNum(pos(2), "cine shot ease"), 0.0, 1.0);
            }
            else if (what == "simnow")
            {
                cineKeys();
                cine_.shots[cineShot_].simStartValid = true;
                cine_.shots[cineShot_].simStart = (double)simDayJ2000 * 86400.0 + simSecInDay;
            }
            else if (!what.empty() && isdigit((unsigned char)what[0]))
                cineShot_ = std::clamp((int)parseNum(what, "cine shot") - 1, 0, std::max(0, (int)cine_.shots.size() - 1));
            else
                fail("cine shot: add [name] | del | <n> (1-based) | look [clear] | simrate <x> | simnow | follow <sel|off|index> | ease <0-1>");
            cineKeys();
            r["shot"] = cineShot_ + 1;
            r["shots"] = shotJson();
            r["message"] = "shot " + std::to_string(cineShot_ + 1) + " of " + std::to_string(cine_.shots.size());
            return Status::Done;
        }
        if (sub == "key")
        {
            // The current view as a key (`path key` sets channels explicitly): at t= or 2 s after the last.
            std::vector<CineKey> &K = cineKeys();
            CineKey k = cineCurrentPose();
            k.t = c.has("t") ? c.num("t", 0.0) : (K.empty() ? 0.0 : K.back().t + 2.0);
            if (!K.empty() && k.t <= K.back().t)
                fail("cine key: times must increase");
            if (K.empty() && !cine_.shots[cineShot_].simStartValid)
            {
                cine_.shots[cineShot_].simStartValid = true;
                cine_.shots[cineShot_].simStart = k.simT;
            }
            K.push_back(k);
            r["keys"] = K.size();
            r["message"] = "key " + std::to_string(K.size()) + " at t=" + std::to_string(k.t);
            return Status::Done;
        }
        if (sub == "save" || sub == "load")
        {
            std::string err;
            if (sub == "save" ? !cineSave(pos(1), err) : !cineLoad(pos(1), err))
                fail("cine " + sub + ": " + err);
            r["shots"] = shotJson();
            r["message"] = cineStatus_;
            return Status::Done;
        }
        if (sub == "state")
        {
            r["name"] = cine_.name;
            r["shot"] = cineShot_ + 1;
            r["shots"] = shotJson();
            r["duration_s"] = cine_.duration();
            r["json"] = cineToJson(cine_);
            r["message"] = cine_.name + ": " + std::to_string(cine_.shots.size()) + " shots, " + std::to_string(cine_.duration()) + " s";
            return Status::Done;
        }
        if (sub == "preview")
        {
            // cine preview <file> [shot=N] [scale=0.5] [fps=30]: load a saved cinematic and record its PREVIEW (rendered in
            // motion at a fixed 1/fps, no settle, no HQ) into one .mp4 at `scale` of the window, for checking framing and
            // motion. Pending until the file is written; the result names it. shot=N records that shot alone (_shotN).
            if (a.frame == 0)
            {
                std::string err;
                if (!pos(1).empty() && !cineLoad(pos(1), err))
                    fail("cine preview: " + err);
                if (cine_.shots.empty())
                    fail("cine preview: the cinematic has no shots");
                const bool oneShot = c.has("shot");
                if (oneShot)
                    cineShot_ = std::clamp((int)c.num("shot", 1.0) - 1, 0, (int)cine_.shots.size() - 1);
                cineExportFps_ = (float)std::clamp(c.num("fps", 30.0), 1.0, 240.0);
                cineVideoScale_ = (float)std::clamp(c.num("scale", 0.5), 0.25, 1.0);
                cineVideoTag_ = oneShot ? "_shot" + std::to_string(cineShot_ + 1) : std::string();
                cineBlurSubs_ = 1.0f;
                cineVideoExport_ = true;
                cineStart(CineRun::ExportPreview, oneShot);
                if (!cineActive())
                {
                    cineVideoScale_ = 1.0f;
                    cineVideoTag_.clear();
                    fail("cine preview: " + cineStatus_);
                }
                a.scratch["t0"] = harness::nowS();
                a.scratch["path"] = video_.options().path;
                return Status::Pending;
            }
            if (cineActive() || video_.busy())
                return Status::Pending;
            cineVideoScale_ = 1.0f;
            cineVideoTag_.clear();
            r["frames"] = cineFrame_;
            r["path"] = a.scratch["path"];
            r["video"] = video_.lastResult();
            r["wall_s"] = harness::nowS() - a.scratch["t0"].get<double>();
            r["message"] = cineStatus_;
            return Status::Done;
        }
        if (sub == "play" || sub == "export")
        {
            // Pending until the playback / export ends. play [shot]; export preview|hq [fps=] [scale=] [frames=] [shot].
            if (a.frame == 0)
            {
                const std::string mode = lower(pos(1));
                const bool oneShot = c.flag("shot", false) || mode == "shot" || lower(pos(2)) == "shot";
                if (c.has("fps"))
                    cineExportFps_ = (float)std::clamp(c.num("fps", 30.0), 1.0, 240.0);
                if (c.has("scale"))
                    photoScaleSetting = std::clamp((float)c.num("scale", 2.0), 1.0f, 4.0f);
                if (c.has("frames"))
                    photoSettleFrames = std::clamp((float)c.num("frames", 48.0), 4.0f, 240.0f);
                if (c.has("blur"))
                    cineBlurSubs_ = (float)std::clamp(c.num("blur", 1.0), 1.0, 32.0);
                if (sub == "play")
                    cineStart(CineRun::Play, oneShot);
                else if (mode == "hq")
                    cineStart(CineRun::ExportHQ, oneShot);
                else if (mode == "preview" || mode == "video")
                {
                    cineVideoExport_ = mode == "video";
                    cineStart(CineRun::ExportPreview, oneShot);
                }
                else
                    fail("cine export: preview | video | hq [fps=] [scale=] [frames=] [blur=] [shot]");
                if (!cineActive())
                    fail("cine " + sub + ": " + cineStatus_);
                a.scratch["t0"] = harness::nowS();
                return Status::Pending;
            }
            if (cineActive() || screenshotRequested || screenshotCopyPending || screenshotEncoding.load() || video_.busy())
                return Status::Pending;
            r["frames"] = cineFrame_;
            r["dir"] = cineOutDir_;
            if (lower(pos(1)) == "video")
                r["video"] = video_.lastResult();
            r["wall_s"] = harness::nowS() - a.scratch["t0"].get<double>();
            r["message"] = cineStatus_;
            return Status::Done;
        }
        if (sub == "stop")
        {
            cineStop("Stopped");
            r["message"] = "stopped";
            return Status::Done;
        }
        fail("cine: new [name] | name <n> | shot add|del|<n>|look [clear]|simrate <x>|simnow | key [t=] | play [shot] | "
             "export preview|hq [fps=] [scale=] [frames=] [blur=] [shot] | preview <file> [shot=] [scale=0.5] [fps=30] | save [file] | load <file> | state | stop");
    }();

    if (n == "photo") return SAT_OWN
    {
        const bool busy = photoState != 0 || screenshotRequested || screenshotCopyPending || screenshotEncoding.load();
        if (!a.scratch.contains("requested"))
        {
            if (busy)
                return Status::Pending;
            const std::string name = safeName(pos(0));
            if (c.has("scale"))
                photoScaleSetting = std::clamp((float)c.num("scale", 2.0), 1.0f, 4.0f);
            if (c.has("frames"))
                photoSettleFrames = std::clamp((float)c.num("frames", 48.0), 4.0f, 240.0f);
            photoPathOverride = harnessRunner_->capturePath(name, ".png");
            requestPhoto();
            if (photoState == 0)
                fail("photo: could not start (screenshots unsupported?)");
            a.scratch["requested"] = true;
            a.scratch["name"] = name;
            return Status::Pending;
        }
        if (busy)
            return Status::Pending;
        const std::string png = harnessRunner_->capturePath(a.scratch["name"], ".png");
        uint32_t w = 0, h = 0;
        if (!fs::exists(png) || !pngSize(png, w, h))
            fail("photo: no image was written");
        r["path"] = png;
        r["width"] = w;
        r["height"] = h;
        return Status::Done;
    }();

    // ── capture / state ─────────────────────────────────────────────────────────
    if (n == "capture" || n == "screenshot") return SAT_OWN
    {
        const bool busy = screenshotRequested || screenshotCopyPending || screenshotEncoding.load();
        if (!a.scratch.contains("requested"))
        {
            if (busy)
                return Status::Pending; // a previous capture is still encoding
            if (ctx_ && !ctx_->screenshotSupported)
                fail("capture: this GPU/driver can't copy from the swapchain (no TRANSFER_SRC)");
            const std::string name = safeName(pos(0));
            screenshotPath = harnessRunner_->capturePath(name, ".png");
            screenshotIncludeUI = c.flag("ui", false);
            screenshotScale = (float)c.num("scale", 1.0);
            if (screenshotScale <= 0.0f || screenshotScale > 16.0f)
                fail("capture: scale must be in (0, 16]");
            if (c.has("crop"))
            {
                int x, y, w, h;
                if (sscanf(c.str("crop").c_str(), "%d,%d,%d,%d", &x, &y, &w, &h) != 4 || w <= 0 || h <= 0)
                    fail("capture: crop=x,y,w,h in frame pixels");
                screenshotCrop[0] = x;
                screenshotCrop[1] = y;
                screenshotCrop[2] = w;
                screenshotCrop[3] = h;
            }
            a.scratch["requested"] = true;
            a.scratch["name"] = name;
            a.scratch["state"] = harnessStateJson();
            a.scratch["serial"] = screenshotSerial_;
            screenshotRequested = true;
            return Status::Pending;
        }
        // Done once the pixels are read back and handed to the encoder (2026-10-25): the PNG is written on its thread
        // while the script goes on (the next capture waits for it; quitting joins it). It waited for the encode, ~0.7
        // s a 1080p capture of the app showing a still frame. wait=1: the old behaviour (the PNG is on disk).
        const bool waitEncode = c.flag("wait", false);
        if (waitEncode ? busy : (screenshotRequested || screenshotCopyPending))
            return Status::Pending;
        const std::string name = a.scratch["name"];
        const std::string png = harnessRunner_->capturePath(name, ".png");
        uint32_t w = 0, h = 0;
        if (waitEncode)
        {
            if (!fs::exists(png) || !pngSize(png, w, h))
                fail("capture: no image was written (see the log)");
        }
        else
        {
            if (screenshotSerial_ == a.scratch["serial"].get<uint64_t>())
                fail("capture: the frame was not read back (see the log)");
            w = screenshotLastW_;
            h = screenshotLastH_;
        }
        json side = {{"name", name},
                     {"png", png},
                     {"width", w},
                     {"height", h},
                     {"ui", c.flag("ui", false)},
                     {"crop", c.str("crop")},
                     {"scale", c.num("scale", 1.0)},
                     {"command", c.text},
                     {"state", a.scratch["state"]}};
        const std::string sidecar = harnessRunner_->capturePath(name, ".json");
        std::ofstream(sidecar) << side.dump(2) << '\n';
        r["png"] = png;
        r["sidecar"] = sidecar;
        r["width"] = w;
        r["height"] = h;
        r["message"] = name + ".png " + std::to_string(w) + "x" + std::to_string(h);
        return Status::Done;
    }();
    if (n == "state") return SAT_OWN
    {
        harnessStateStv_ = c.flag("sun_volume", false);
        r = harnessStateJson();
        harnessStateStv_ = false;
        if (!c.pos.empty())
        {
            const std::string path = harnessRunner_->capturePath(safeName(pos(0)), ".state.json");
            std::ofstream(path) << r.dump(2) << '\n';
            r["file"] = path;
        }
        r["message"] = r["time"]["utc"].get<std::string>() + "  " + std::to_string(obsLatDeg) + ", " +
                       std::to_string(obsLonDeg);
        return Status::Done;
    }();

    // ── audio ───────────────────────────────────────────────────────────────────
    // `audio [state [name]]` — the ambience context and layer gains. `audio record <name> [seconds=8]
    // [bus=ambience|music|sfx|all|music+ambience] [solo=<layer>]` — renders the mix offline into
    // captures/<name>.wav (+ <name>.json: the state and the levels). `audio force <layer> <gain>|off`
    // pins a layer's gain (calibrating one voice anywhere); `audio force off` releases them all.
    if (n == "audio") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        if (!ambience_)
            updateAmbience(0.0f); // loads the table (it otherwise loads on the first recordCompute)
        if (!ambience_ || !ambience_->loaded())
        {
            a.error = "ambience is not loaded (assets/sound/ambience/ambience.json - see satlight_log.txt)";
            return Status::Error;
        }
        if (sub.empty() || sub == "state")
        {
            r = ambience_->stateJson();
            r["tonality"] = tonalityJson();
#ifdef __EMSCRIPTEN__
            {
                const websound::Stats o = websound::stats();
                r["output"] = {{"playing", o.running}, {"gaps", o.gaps}, {"gap_ms", o.gapMs}, {"ahead_ms", o.aheadMs}, {"target_ms", o.targetMs},
                               {"mixed_s", o.mixedS}, {"mix_ms", o.mixMs}, {"browser_delay_ms", o.latencyMs}};
            }
#endif
            if (!pos(1).empty())
            {
                const std::string path = harnessRunner_->capturePath(safeName(pos(1)), ".audio.json");
                std::ofstream(path) << r.dump(2) << '\n';
                r["file"] = path;
            }
            std::string msg;
            for (const auto &id : r["audible"])
                msg += (msg.empty() ? "" : ", ") + id.get<std::string>();
            r["message"] = msg.empty() ? "(silence)" : msg;
            return Status::Done;
        }
        // `audio expect a,b [absent=c,d] [min=0.05]`: fails unless every listed layer is at least
        // `min` gain and every `absent` one below it — a location tour checks itself.
        if (sub == "expect")
        {
            const json st = ambience_->stateJson();
            const float minGain = (float)c.num("min", 0.05);
            auto gainOf = [&](const std::string &id) -> float
            {
                for (const auto &l : st["layers"])
                    if (l["id"] == id)
                        return l["gain"].get<float>();
                return -1.0f;
            };
            auto split = [](const std::string &list)
            {
                std::vector<std::string> out;
                size_t b = 0;
                while (b <= list.size())
                {
                    const size_t e = list.find(',', b);
                    const std::string t = list.substr(b, e == std::string::npos ? std::string::npos : e - b);
                    if (!t.empty())
                        out.push_back(t);
                    if (e == std::string::npos)
                        break;
                    b = e + 1;
                }
                return out;
            };
            std::string fails;
            for (const std::string &id : split(pos(1)))
            {
                const float g = gainOf(id);
                if (g < 0.0f)
                    fails += " no layer '" + id + "';";
                else if (g < minGain)
                    fails += " " + id + " is " + std::to_string(g) + ";";
            }
            for (const std::string &id : split(c.str("absent")))
            {
                const float g = gainOf(id);
                if (g < 0.0f)
                    fails += " no layer '" + id + "';";
                else if (g >= minGain)
                    fails += " " + id + " should be silent but is " + std::to_string(g) + ";";
            }
            r["audible"] = st["audible"];
            r["drivers"] = st["drivers"];
            if (!fails.empty())
            {
                std::string audible;
                for (const auto &id : st["audible"])
                    audible += (audible.empty() ? "" : ", ") + id.get<std::string>();
                a.error = "ambience expectation failed:" + fails + " (audible: " + audible + ")";
                return Status::Error;
            }
            std::string msg;
            for (const auto &id : st["audible"])
                msg += (msg.empty() ? "" : ", ") + id.get<std::string>();
            r["message"] = "ok: " + msg;
            return Status::Done;
        }
        if (sub == "music")
        {
            if (!audio_)
            {
                a.error = "no audio system";
                return Status::Error;
            }
            const std::string op = lower(pos(1));
            if (op == "next")
                audio_->nextTrack();
            else if (op == "prev")
                audio_->prevTrack();
            else if (op == "pause")
                audio_->setMusicPaused(true);
            else if (op == "play")
                audio_->setMusicPaused(false);
            else if (op == "end")
                audio_->endTrack(); // offline a track never ends by itself: this reaches the gap
            else if (!op.empty() && op != "state")
            {
                a.error = "audio music [next|prev|pause|play|end|state]";
                return Status::Error;
            }
            r = {{"track", audio_->trackIndex()},       {"name", audio_->trackName(audio_->trackIndex())},
                 {"tracks", audio_->trackCount()},      {"paused", audio_->musicPaused()},
                 {"gap_remaining_s", audio_->gapRemaining()}, {"gap_s", audio_->musicGap()},
                 {"altitude_fade", audio_->musicFade()}, {"has_upwell", audio_->trackHasUpwell()},
                 {"upwell_gain", audio_->upwellGain()}};
            r["message"] = audio_->trackName(audio_->trackIndex()) + (audio_->musicPaused() ? " (paused)" : "") +
                           " - track " + std::to_string(audio_->trackIndex() + 1) + "/" +
                           std::to_string(audio_->trackCount());
            return Status::Done;
        }
        // `audio tonality [wait]`: the key the ambience is in (the playing track's, from its analysis)
        // — root, source, key, chord, scale. `wait` holds the script until every track is analysed.
        if (sub == "tonality")
        {
            if (lower(pos(1)) == "wait" && musicLib_ && musicLib_->pending() > 0)
            {
                if (harness::nowS() - a.startWall > 60.0)
                {
                    a.error = "music analysis still pending after 60 s";
                    return Status::Error;
                }
                return Status::Pending;
            }
            r = tonalityJson();
            r["message"] = tonalityLine();
            return Status::Done;
        }
        if (sub == "force")
        {
            const std::string id = pos(1);
            if (id == "off" || id.empty())
            {
                ambience_->releaseForced();
                r["message"] = "released all forced layers";
                return Status::Done;
            }
            const std::string v = lower(pos(2));
            const float g = (v == "off" || v.empty()) ? -1.0f : (float)parseNum(v, "audio force");
            if (!ambience_->force(id, g))
            {
                a.error = "no ambience layer '" + id + "'";
                return Status::Error;
            }
            r["message"] = id + (g < 0.0f ? " released" : " forced to " + v);
            return Status::Done;
        }
        if (sub == "record")
        {
            if (!audio_)
            {
                a.error = "no audio system";
                return Status::Error;
            }
            const std::string name = safeName(pos(1).empty() ? "audio" : pos(1));
            const double seconds = c.num("seconds", 8.0);
            uint32_t mask = 0;
            const std::string bus = lower(c.str("bus", "ambience"));
            if (bus == "all")
                mask = AudioSystem::BusAll;
            if (bus.find("music") != std::string::npos)
                mask |= AudioSystem::BusMusic;
            if (bus.find("sfx") != std::string::npos)
                mask |= AudioSystem::BusSfx;
            if (bus.find("ambience") != std::string::npos)
                mask |= AudioSystem::BusAmbience;
            if (mask == 0)
            {
                a.error = "bus= must name music, sfx, ambience (joined by +) or all";
                return Status::Error;
            }
            // solo=<layer> or solo=<a>+<b> (2026-11-21: two layers heard together, e.g. rocket+impact).
            int solo = -1;
            if (c.has("solo"))
            {
                std::string names = c.str("solo"), second;
                const size_t plus = names.find('+');
                if (plus != std::string::npos)
                {
                    second = names.substr(plus + 1);
                    names = names.substr(0, plus);
                }
                auto voiceOf = [&](const std::string &id, int &voice) {
                    const int li = ambience_->layerIndex(id);
                    if (li < 0)
                    {
                        a.error = "no ambience layer '" + id + "'";
                        return false;
                    }
                    voice = ambience_->layerVoice(li);
                    if (voice < 0)
                    {
                        a.error = "layer '" + id + "' has no voice here (silent, events-only, or failed); "
                                  "`audio force " + id + " 1` first";
                        return false;
                    }
                    return true;
                };
                if (!voiceOf(names, solo))
                    return Status::Error;
                if (!second.empty())
                {
                    int solo2 = -1;
                    if (!voiceOf(second, solo2))
                        return Status::Error;
                    audio_->setSolo2(solo2);
                }
            }
            const std::string path = harnessRunner_->capturePath(name, ".wav");
            AudioSystem::RenderStats st;
            std::string err;
            // Thunder is streamed per frame from the sound shells: the render's own clock carries them on (sim time
            // itself stands still during a render), so a flash spawned before the record is heard arriving in it.
            thunderRecording_ = false;
            const bool ok = audio_->renderWav(path, seconds, mask, solo,
                                              [this](float dt) { ambience_->tickEvents(dt, audio_); thunderRecordTick(dt); }, st, err);
            thunderRecording_ = false;
            thunderPrevValid_ = false;   // the next real frame starts from its own time: no reversed replay
            if (!ok)
            {
                a.error = err;
                return Status::Error;
            }
            r["file"] = path;
            r["seconds"] = st.seconds;
            r["rms_db"] = st.rmsDb;
            r["peak_db"] = st.peakDb;
            r["rms_db_per_second"] = st.rmsDbPerSecond;
            r["bus"] = bus;
            if (c.has("solo"))
                r["solo"] = c.str("solo");
            r["audible"] = ambience_->stateJson()["audible"];
            json side = harnessStateJson();
            side["audio_record"] = r;
            std::ofstream(harnessRunner_->capturePath(name, ".json")) << side.dump(2) << '\n';
            char buf[512];
            snprintf(buf, sizeof(buf), "%s: %.1f s, RMS %.1f dBFS, peak %.1f dBFS", path.c_str(), st.seconds, st.rmsDb,
                     st.peakDb);
            r["message"] = buf;
            return Status::Done;
        }
        a.error = "audio [state [name]] | record <name> [seconds=] [bus=] [solo=<layer>[+<layer>]] | expect <layers> [absent=<layers>] "
                  "[min=] | force <layer> <gain|off> | force off | music [...] | tonality [wait]";
        return Status::Error;
    }();

    // ── hitches (src/FrameProfile.h) ────────────────────────────────────────────────
    if (n == "hitches") return SAT_OWN
    {
        fprof::State &fs = fprof::st();
        if (pos(0) == "clear")
        {
            fs.hitches.clear();
            fs.walls.clear();
            r["message"] = "hitches cleared";
            return Status::Done;
        }
        if (pos(0) == "threshold")
        {
            fs.thresholdMs = (float)parseNum(pos(1), "hitches threshold");
            r["message"] = "hitch threshold " + pos(1) + " ms";
            return Status::Done;
        }
        const int top = (int)c.num("top", 8.0);
        const int maxList = (int)c.num("list", 25.0);
        std::vector<float> w(fs.walls.begin(), fs.walls.end());
        json st = json::object();
        if (!w.empty())
        {
            std::vector<float> v = w;
            std::sort(v.begin(), v.end());
            double sum = 0.0;
            for (float x : v)
                sum += x;
            auto q = [&](double p) { return v[std::min(v.size() - 1, (size_t)(p * (v.size() - 1) + 0.5))]; };
            int over50 = 0, over100 = 0, over250 = 0;
            for (float x : v)
            {
                over50 += x > 50.0f;
                over100 += x > 100.0f;
                over250 += x > 250.0f;
            }
            st = {{"frames", v.size()}, {"mean", sum / v.size()}, {"p50", q(0.5)}, {"p90", q(0.9)}, {"p99", q(0.99)},
                  {"max", v.back()}, {"over_50", over50}, {"over_100", over100}, {"over_250", over250}};
        }
        r["wall_ms"] = st;
        r["threshold_ms"] = fs.thresholdMs;
        // Per section: summed and largest ms over the hitch frames (where the hitches' time went).
        std::map<std::string, std::pair<double, double>> agg;
        for (const fprof::Frame &f : fs.hitches)
            for (const fprof::Entry &e : f.e)
            {
                auto &x = agg[e.name];
                x.first += e.ms;
                x.second = std::max(x.second, (double)e.ms);
            }
        std::vector<std::pair<std::string, std::pair<double, double>>> av(agg.begin(), agg.end());
        // `bysum=1`: every section, by summed time (with hitches threshold 1 that is the mean frame's breakdown).
        const bool bySum = c.num("bysum", 0.0) > 0.5;
        if (bySum)
            std::sort(av.begin(), av.end(), [](const auto &x, const auto &y) { return x.second.first > y.second.first; });
        else
            std::sort(av.begin(), av.end(), [](const auto &x, const auto &y) { return x.second.second > y.second.second; });
        json secs = json::array();
        for (size_t i = 0; i < av.size() && (bySum || i < 30); ++i)
            secs.push_back({{"name", av[i].first}, {"max_ms", av[i].second.second}, {"sum_ms", av[i].second.first}});
        r["sections_in_hitches"] = secs;
        std::vector<const fprof::Frame *> hv;
        for (const fprof::Frame &f : fs.hitches)
            hv.push_back(&f);
        std::sort(hv.begin(), hv.end(), [](const fprof::Frame *x, const fprof::Frame *y) { return x->netMs > y->netMs; });
        json hl = json::array();
        for (size_t i = 0; i < hv.size() && (int)i < maxList; ++i)
            hl.push_back(fprof::describe(*hv[i], top));
        r["hitches"] = hl;
        r["hitch_count"] = fs.hitches.size();
        char buf[200];
        snprintf(buf, sizeof(buf), "%zu frames: p99 %.1f ms, max %.1f ms, %zu hitches > %.0f ms",
                 w.size(), st.empty() ? 0.0 : st["p99"].get<double>(), st.empty() ? 0.0 : st["max"].get<double>(),
                 fs.hitches.size(), (double)fs.thresholdMs);
        r["message"] = buf;
        return Status::Done;
    }();

    // ── perf ────────────────────────────────────────────────────────────────────
    if (n == "perf") return SAT_OWN
    {
        static constexpr const char *const *kBucketKeys = kGpuBucketKeys;
        static const char *kCpuKeys[CPU_COUNT] = {"build_ui", "update_positions", "beam_readback", "update_stars",
                                                  "light_pollution_dome", "update_planets", "orbit_rebake", "kessler", "launches"};
        constexpr int kWarmup = 3; // gpuMsRaw lags a frame; skip the frames around the command itself
        const int frames = (int)c.num("frames", pos(0).empty() ? 60.0 : parseNum(pos(0), "perf"));
        if (a.frame == 0)
        {
            if (!ctx_ || ctx_->timestampPeriodNs <= 0.0)
                fail("perf: GPU timestamp queries are not supported on this device");
            a.scratch["gpu"] = std::vector<double>(kGpuBuckets, 0.0);
            a.scratch["cpu"] = std::vector<double>(CPU_COUNT, 0.0);
            a.scratch["totals"] = json::array();
            a.scratch["walls"] = json::array();
            a.scratch["last"] = harness::nowS();
            a.scratch["fif"] = std::vector<double>(6, 0.0);
            return Status::Pending;
        }
        const double now = harness::nowS();
        const double wall = (now - a.scratch["last"].get<double>()) * 1000.0;
        a.scratch["last"] = now;
        if (a.frame > kWarmup)
        {
            for (int b = 0; b < kGpuBuckets; ++b)
                a.scratch["gpu"][b] = a.scratch["gpu"][b].get<double>() + gpuMsRaw[b];
            for (int k = 0; k < CPU_COUNT; ++k)
                a.scratch["cpu"][k] = a.scratch["cpu"][k].get<double>() + cpuMsRaw[k];
            a.scratch["totals"].push_back(gpuMsRawTotal);
            a.scratch["walls"].push_back(wall);
            if (ctx_)
            {
                // Frames in flight: what the previous frame uploaded and waited for (VulkanContext::FrameStats).
                const auto &fs = ctx_->frameStatsLast;
                const double v[6] = {(double)fs.uploadBytes, (double)fs.patchBytes, (double)fs.copies, (double)fs.drains,
                                     (double)fs.descWrites, (double)fs.oneTimeSubmits};
                for (int k = 0; k < 6; ++k)
                    a.scratch["fif"][k] = a.scratch["fif"][k].get<double>() + v[k];
            }
        }
        if (a.frame < kWarmup + frames)
            return Status::Pending;
        std::vector<double> tot = a.scratch["totals"].get<std::vector<double>>();
        std::vector<double> walls = a.scratch["walls"].get<std::vector<double>>();
        auto stats = [](std::vector<double> v)
        {
            std::sort(v.begin(), v.end());
            double sum = 0;
            for (double x : v)
                sum += x;
            auto q = [&](double p) { return v[std::min(v.size() - 1, (size_t)(p * (v.size() - 1) + 0.5))]; };
            return json{{"mean", sum / v.size()}, {"min", v.front()}, {"p50", q(0.5)}, {"p90", q(0.9)}, {"max", v.back()}};
        };
        json g;
        for (int b = 0; b < kGpuBuckets; ++b)
            g[kBucketKeys[b]] = a.scratch["gpu"][b].get<double>() / frames;
        json cpu;
        for (int k = 0; k < CPU_COUNT; ++k)
            cpu[kCpuKeys[k]] = a.scratch["cpu"][k].get<double>() / frames;
        r["frames"] = frames;
        r["gpu_ms"] = g;
        r["gpu_total_ms"] = stats(tot);
        r["cpu_ms"] = cpu;
        r["wall_frame_ms"] = stats(walls);
        {
            const std::vector<double> f = a.scratch["fif"].get<std::vector<double>>();
            r["frames_in_flight"] = {{"frames_in_flight", ctx_ ? ctx_->framesInFlight : 1u},
                                     {"upload_kb_per_frame", f[0] / frames / 1024.0},
                                     {"patch_kb_per_frame", f[1] / frames / 1024.0},
                                     {"copies_per_frame", f[2] / frames},
                                     {"drains", f[3]},
                                     {"descriptor_writes", f[4]},
                                     {"one_time_submits", f[5]}};
        }
        r["fixed_dt"] = harness::options().fixedDt;
        r["state"] = harnessStateJson();
        r["state"].erase("gpu_ms_last_frame");
        if (c.has("name"))
        {
            json rec = r;
            rec["record_kind"] = "harness_sample";
            rec["name"] = c.str("name");
            appendPerfRecord(rec);
        }
        char buf[128];
        snprintf(buf, sizeof(buf), "GPU %.2f ms (p90 %.2f), frame %.2f ms over %d frames", r["gpu_total_ms"]["mean"].get<double>(),
                 r["gpu_total_ms"]["p90"].get<double>(), r["wall_frame_ms"]["mean"].get<double>(), frames);
        r["message"] = buf;
        return Status::Done;
    }();
    // ── gpu ─────────────────────────────────────────────────────────────────────
    // The browser's own clock (no timestamps on a phone): whole frames, each pass by itself, and shaders left out by name.
    if (n == "gpu")
    {
        const std::string sub = lower(pos(0));
        if (sub == "models") // (a phone's: from what distance on a satellite's model is drawn, how many have a shadow map)
        {
            if (!pos(1).empty())
                phoneModels_.startM = std::clamp((float)std::atof(pos(1).c_str()), 0.0f, 1.0e6f);
            phoneModels_.shadowed = std::clamp((int)c.num("shadowed", phoneModels_.shadowed), 0, 4);
            if (c.has("keep"))
                meshRenderer.setShadowKeep(c.num("keep", 1) != 0);
            if (c.has("window"))
                meshRenderer.setGbufWindow(c.num("window", 1) != 0);
            if (c.has("glints"))
            {
                const std::string g = lower(c.str("glints"));
                phoneGlintsWay(g == "off" ? 0 : g == "whole" ? 1 : g == "check" ? 3 : 2);
            }
            r["message"] = "gpu: models from " + std::to_string(phoneModels_.startM) + " m on, " + std::to_string(phoneModels_.shadowed) + " with a shadow map";
            return Status::Done;
        }
        if (sub == "slots") // (a phone's, here too: the orbit pass without counters that threads share)
        {
            const std::string how = lower(pos(1));
            const int mode = how == "off" ? 0 : how == "stay" ? 1 : how == "move" ? 2 : how == "on" ? 3 : -1;
            if (mode < 0 || (mode > 0 && !phoneSlots_.pipe))
                fail(mode < 0 ? "gpu slots: on|off|stay|move" : "gpu slots: start with SATLIGHTSIM_ORBIT_SLOTS (0 to 3)");
            phoneSlots_.mode = mode;
            satOrbitCacheFrames = 0;    // (a paused sky would go on with what it has)
            r["message"] = "gpu: slots " + how;
            return Status::Done;
        }
        if (sub == "flight") // (a phone's: what it does for the ground during a flight to a satellite and home)
        {
            const std::string how = lower(pos(1));
            if (how != "on" && how != "off")
                fail("gpu flight: on|off");
            groundFlightOn_ = how == "on";
            for (uint32_t &v : groundFlightDone_)
                v = 0;
            r["message"] = "gpu: the ground in a flight " + how;
            return Status::Done;
        }
        if (sub == "cool") // (a phone's: the step it takes when it has become warm)
        {
            const std::string how = lower(pos(1));
            if (how != "auto" && (how.empty() || how.find_first_not_of("0123456789") != std::string::npos))
                fail("gpu cool: auto|0|1");
            phoneCool_.fixed = how == "auto" ? -1 : std::clamp(std::atoi(how.c_str()), 0, kPhoneCoolMost);
            r["message"] = "gpu: a warm phone's step " + how;
            return Status::Done;
        }
        if (sub == "short") // (a phone's: the satellites' passes in short direct dispatches, or in one long one as it was)
        {
            const std::string how = lower(pos(1));
            if (how != "on" && how != "off" && !how.empty())
                fail("gpu short: [on|off] [bound=0|1] [rest=0|1] [ground=0|1|2] [sky=0|1] [view=0|1|2] [merge=0|1] [high=0|1] [lit=0|1] [water=0|1] [draws=0|1|2] [second=0|1|2|-1] [hold=<ms>] [piece=512|1024|2048|4096] [guess=0|1] [lists=0|1] [fast=0|1] [moving=0|1] [to=<km>] [check=<n>]");
            if (!how.empty())
                phoneShort_.on = how == "on";
            phoneShort_.bound = c.num("bound", phoneShort_.bound ? 1 : 0) != 0;
            phoneShort_.rest = c.num("rest", phoneShort_.rest ? 1 : 0) != 0;
            phoneShort_.ground = std::clamp((int)c.num("ground", phoneShort_.ground), 0, 2);
            phoneShort_.groundMost = 0;
            phoneSkyShort_ = c.num("sky", phoneSkyShort_ ? 1 : 0) != 0;
            phoneView_.on = std::clamp((int)c.num("view", phoneView_.on), 0, 2);
            phoneView_.merge = c.num("merge", phoneView_.merge ? 1 : 0) != 0, phoneView_.high = c.num("high", phoneView_.high ? 1 : 0) != 0;
            phoneShort_.lit = c.num("lit", phoneShort_.lit ? 1 : 0) != 0, phoneList_.litCut = phoneList_.litLeft = 0;
            phoneView_.wet = c.num("water", phoneView_.wet ? 1 : 0) != 0;
            phoneView_.made = phoneView_.frames[0] = phoneView_.frames[1] = 0;
            phoneView_.rest = 0, phoneView_.use = phoneView_.build = -1;
            phoneShort_.piece = std::clamp((uint32_t)c.num("piece", phoneShort_.piece), 512u, 4096u) / 512u * 512u;
            phoneShort_.guess = c.num("guess", phoneShort_.guess ? 1 : 0) != 0, phoneShort_.guessed = 0;
            phoneShort_.lists = c.num("lists", phoneShort_.lists ? 1 : 0) != 0;
            phoneShort_.moving = c.num("moving", phoneShort_.moving ? 1 : 0) != 0;
            phoneShort_.listsTo = 1000.0 * c.num("to", phoneShort_.listsTo / 1000.0);
            {
                const int every = std::max(0, (int)c.num("check", phoneCheck_.every));
                const PhoneRestCheck was = phoneCheck_;
                phoneCheck_ = {}, phoneCheck_.every = every, phoneCheck_.listT = was.listT, phoneCheck_.enu = was.enu, phoneCheck_.view = was.view;
            }
            phoneShort_.fast = c.num("fast", phoneShort_.fast ? 1 : 0) != 0;
            phoneShort_.holdMs = std::clamp((float)c.num("hold", phoneShort_.holdMs), 0.0f, 1000.0f);
            phoneShort_.draws = std::clamp((int)c.num("draws", phoneShort_.draws), 0, 2);
            phoneRes_.second = std::clamp((int)c.num("second", phoneRes_.second), -1, 2);
            phoneList_.longest = phoneList_.walked[0] = phoneList_.walked[1] = phoneList_.cut = phoneList_.over = phoneList_.held = phoneList_.saved = phoneRes_.rested = phoneRes_.frames = 0;
            std::fill(std::begin(phoneRes_.stopped), std::end(phoneRes_.stopped), 0u);
            phoneWater_.most = {}, phoneWater_.cut = phoneWater_.over = 0;
            satOrbitCacheFrames = 0;
            r["message"] = "gpu: short " + how;
            return Status::Done;
        }
        if (sub == "list") // what is in the last visible list, on a screen `w` x `h` with this view's field (a PC: it waits for the graphics card)
        {
            VulkanContext &ctx = *ctx_;
            vkDeviceWaitIdle(ctx.device);
            const auto readBack = [&](VkBuffer from, VkDeviceSize at, size_t bytes) {
                std::vector<uint8_t> out(bytes);
                if (bytes == 0)
                    return out;
                VkBuffer buf = VK_NULL_HANDLE;
                VmaAllocation mem = VK_NULL_HANDLE;
                ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, buf, mem);
                VkCommandBuffer cmd = ctx.beginOneTimeCommands();
                const VkBufferCopy part{at, 0, bytes};
                vkCmdCopyBuffer(cmd, from, buf, 1, &part);
                ctx.endOneTimeCommands(cmd);
                void *p = nullptr;
                vmaMapMem(ctx.device, mem, 0, VK_WHOLE_SIZE, 0, &p);
                std::memcpy(out.data(), p, bytes);
                vmaUnmapMem(ctx.device, mem);
                ctx.deferDestroy(buf, mem);
                return out;
            };
            // (header and records of the same frame, the last one)
            const std::vector<uint8_t> headBytes = readBack(satListBuf, 0, sizeof(GpuSatListHeader));
            const GpuSatListHeader &head = *reinterpret_cast<const GpuSatListHeader *>(headBytes.data());
            const uint32_t count = std::min(head.count, visibleCapacity());
            const std::vector<uint8_t> all = readBack(satVisibleBuf, 0, (size_t)count * sizeof(GpuSatVisible));
            const GpuSatVisible *s = reinterpret_cast<const GpuSatVisible *>(all.data());
            if (const std::string file = c.str("file", ""); !file.empty())
            { // the lit ones: satellite (u32), record
                const std::vector<uint8_t> which = readBack(satVisibleIdxBuf, 0, (size_t)count * 4u);
                std::error_code ec;
                std::filesystem::create_directories(harnessRunner_->runDir() + "/captures", ec);
                std::ofstream f(harnessRunner_->runDir() + "/captures/" + file, std::ios::binary);
                for (uint32_t i = 0; i < count; ++i)
                    if (std::max(s[i].flareIntensity, s[i].meshPx) > 0.0f)
                        f.write(reinterpret_cast<const char *>(which.data()) + 4u * i, 4), f.write(reinterpret_cast<const char *>(s + i), sizeof(s[i]));
            }
            if (phoneList_.shown > 0)
            { // are those the draws go over just the lit ones of this list?
                const std::vector<uint8_t> some = readBack(satVisibleBuf, (VkDeviceSize)visibleCapacity() * sizeof(GpuSatVisible), (size_t)phoneList_.shown * sizeof(GpuSatVisible));
                const GpuSatVisible *u = reinterpret_cast<const GpuSatVisible *>(some.data());
                std::unordered_map<std::string_view, int> left;
                const auto key = [](const GpuSatVisible &v) { return std::string_view(reinterpret_cast<const char *>(&v), sizeof(v)); };
                uint32_t missing = 0, extra = 0;
                for (uint32_t i = 0; i < count; ++i)
                    if (std::max(s[i].flareIntensity, s[i].meshPx) > 0.0f)
                        ++left[key(s[i])];
                for (uint32_t i = 0; i < phoneList_.shown; ++i)
                    if (std::max(u[i].flareIntensity, u[i].meshPx) > 0.0f)
                        if (const auto it = left.find(key(u[i])); it == left.end() || it->second-- <= 0)
                            ++extra;
                for (const auto &e : left)
                    missing += (uint32_t)std::max(e.second, 0);
                r["lit_list"] = {{"shown", phoneList_.shown}, {"count", head.litCount}, {"missing", missing}, {"extra", extra}};
            }
            const double W = c.num("w", 1080), H = c.num("h", 2340), k = 0.5 * H / std::tan(glm::radians((double)camera.fovYDeg) * 0.5);
            const glm::dmat3 V(glm::mat3(camera.viewMatrix()));
            uint64_t lit = 0, bloom = 0, glare = 0, seen = 0, size = 0;
            std::unordered_map<uint64_t, uint32_t> cells, half, alike;
            for (uint32_t i = 0; i < count; ++i)
            {
                const float a = (float)(s[i].color >> 24) / 255.0f, f = std::max(s[i].flareIntensity * a, s[i].meshPx);
                lit += s[i].flareIntensity > 0.0f, bloom += s[i].flareIntensity * a > 1.0f, glare += 0.5f * std::log2(std::max(f, 1.0f)) > glareThreshold;
                const glm::dvec3 p = V * glm::dvec3(s[i].skyDir);
                const double x = p.x / -p.z * k + W / 2, y = -p.y / -p.z * k + H / 2;
                if (s[i].flareIntensity <= 0.0f || p.z >= 0.0 || x < 0 || y < 0 || x >= W || y >= H)
                    continue;
                const double e = std::abs(s[i].angularSize);
                ++seen, size += (uint64_t)(e * e);
                ++cells[(uint64_t)x << 20 | (uint64_t)y], ++half[(uint64_t)(2 * x) << 20 | (uint64_t)(2 * y)], ++alike[(uint64_t)x << 40 | (uint64_t)y << 20 | (uint64_t)e];
            }
            uint32_t crowd = 0;
            for (const auto &e : cells)
                crowd = std::max(crowd, e.second);
            r["list"] = {{"entries", count}, {"lit", lit}, {"bloom", bloom}, {"glare", glare}, {"lit_in_picture", seen}, {"px_of_them", size}, {"pixels", cells.size()}, {"half_pixels", half.size()}, {"pixels_by_size", alike.size()}, {"most_in_one", crowd}};
            r["message"] = "gpu: list " + r["list"].dump();
            return Status::Done;
        }
        if (sub == "lamps") // (a phone's, with SATLIGHTSIM_PHONE here too: the city lamps' cells, only those under the picture, or the whole lattice)
        {
            const std::string how = lower(pos(1));
            phoneCityBlocks_ = how == "off" ? 0 : how == "check" ? 2 : 1;
            r["message"] = std::string("gpu: lamps ") + (phoneCityBlocks_ == 0 ? "all round" : phoneCityBlocks_ == 2 ? "under the picture, every group asked" : "under the picture");
            return Status::Done;
        }
#ifdef __EMSCRIPTEN__
        if (sub == "skip")
        {
            const std::string names = pos(1).empty() || lower(pos(1)) == "none" ? "" : pos(1);
            vkw_skip(names.c_str());
            phoneGroundWait_ = names.empty() ? 60 : 1 << 30, phoneGroundBad_ = 0; // (a black picture is what was asked for)
            r["message"] = names.empty() ? "gpu: every shader runs" : "gpu: left out: " + names;
            return Status::Done;
        }
        if (sub == "overlap" || sub == "align" || sub == "pieces") // (to compare within one page)
        {
            const std::string v = lower(pos(1));
            const int k = v == "on" ? 1 : v == "off" || v.empty() ? 0 : std::atoi(v.c_str());
            sub == "overlap" ? vkw_overlap(k) : sub == "align" ? vkw_align(k) : vkw_per(k);
            r["message"] = "gpu: " + sub + " " + std::to_string(k);
            return Status::Done;
        }
        if (sub == "old") // (how frames are handed to the browser: stream.h; the parts named go the way before, the others the new one)
        {
            const std::string v = lower(pos(1));
            vkw_old(v.c_str());
            r["message"] = "gpu: the way before for: " + (v.empty() || v == "none" ? std::string("nothing") : v);
            return Status::Done;
        }
        if (sub == "stand") // (the flight recorder's test: one long submit in the next frame)
        {
            const std::string v = lower(c.str("then", ""));
            vkw_stand(std::clamp((int)c.num("groups", 4096.0), 1, 65535), std::clamp((int)c.num("times", 1.0), 1, 256), v == "busy" ? 1 : v == "lost" ? 2 : 0);
            r["message"] = "gpu: a long submit in the next frame";
            return Status::Done;
        }
        if (sub != "passes" && sub != "time")
            fail("gpu: time|passes [frames=] [turn=<deg/s>] [quiet=1] | old <stream.news.clock>|none | stand [groups=] [times=] [then=busy|lost] | skip <part of a shader's name,...>|none | overlap on|off | align on|off | pieces <n> | shadows <s> | lamps on|off|check | slots on|off|stay|move");
        fprof::quiet = c.num("quiet", 0.0) > 0.0; // (1: without the sections, as a page without trace= runs)
        const bool passes = sub == "passes";
        const int frames = std::max(1, (int)c.num("frames", passes ? 10.0 : 40.0));
        fprof::State::Window &w = fprof::st().win;
        const auto median = [](std::vector<double> v) {
            std::sort(v.begin(), v.end());
            return v.empty() ? 0.0 : v[v.size() / 2];
        };
        if (a.frame == 0)
        {
            double o[5];
            vkw_report(o), vkw_handing(o);
            w.on = true, w.walls.clear(), w.sum.clear(), w.worst = {};
            phoneReport_.t0 = phoneReport_.last = harness::nowS();
            a.scratch["az"] = camera.azDeg, a.scratch["el"] = camera.elDeg, a.scratch["kept"] = skyKeptN_;
            a.scratch["gpu"] = json::array(), a.scratch["wall"] = json::array(), a.scratch["at"] = a.scratch["t0"] = harness::nowS();
            if (passes)
                vkw_time_passes(1);
            return Status::Pending;
        }
        const double now = harness::nowS();
        phoneReport_.last = now;
        a.scratch["wall"].push_back((now - a.scratch["at"].get<double>()) * 1000.0);
        a.scratch["gpu"].push_back(vkw_gpu_ms());
        a.scratch["at"] = now;
        if (c.has("turn")) // (deg/s: a view that turns, where nothing is kept from the frame before)
            aimCameraAzEl((float)(a.scratch["az"].get<double>() + c.num("turn", 5.0) * (now - a.scratch["t0"].get<double>())), a.scratch["el"].get<float>());
        // (whole seconds of slow frames: stop early rather than hold the phone)
        if (a.frame < frames && now - a.scratch["t0"].get<double>() < c.num("maxs", 20.0))
            return Status::Pending;
        const std::vector<double> wall = a.scratch["wall"].get<std::vector<double>>(), gpu = a.scratch["gpu"].get<std::vector<double>>();
        const double k = (double)wall.size();
        double o[5];
        vkw_report(o);
        if (c.has("turn"))
            aimCameraAzEl(a.scratch["az"].get<float>(), a.scratch["el"].get<float>());
        const int kept = (int)(skyKeptN_ - a.scratch["kept"].get<uint32_t>());
        r["frames"] = wall.size(), r["sky_kept"] = kept, r["turn"] = c.num("turn", 0.0);
        r["render_scale"] = renderScaleNow;
        r["core_ms"] = phoneCoreMs(), r["gpu_reference_ms"] = vkw_gpu_reference(), r["gpu_memory_ms"] = vkw_gpu_memory_reference(); // (fixed work: a phone lowers its clocks)
        char buf[256];
        if (!passes)
        {
            const double span = (now - a.scratch["t0"].get<double>()) * 1000.0;
            r["frame_ms"] = median(wall), r["gpu_ms"] = median(gpu);
            double hand[3];
            vkw_handing(hand);
            r["hand_over_ms"] = hand[0] / k, r["browser_calls_ms"] = hand[1] / k, r["browser_calls"] = hand[2] / k;
            r["waited_ms"] = o[0] / k, r["own_ms"] = std::max(span - o[1], 0.0) / k;
            json most = json::object();
            for (const fprof::Entry &e : fprof::sorted(w.sum))
                if (most.size() < 16 && e.ms / k > 0.05)
                    most[e.name] = std::round(100.0 * e.ms / k) / 100.0;
            r["own_sections_ms"] = most;
            snprintf(buf, sizeof(buf), "gpu time: frame %.1f ms, GPU %.1f, own work %.1f, core %.2f, reference %.1f, at %.0f%%, %d frames, sky kept in %d", median(wall), median(gpu),
                     r["own_ms"].get<double>(), r["core_ms"].get<double>(), r["gpu_reference_ms"].get<double>(), renderScaleNow * 100.0f, (int)k, kept);
        }
        else
        {
            vkw_time_passes(0);
            struct Row { std::string name; double n, ms, least, worst, mb; };
            std::vector<Row> rows;
            double sum = 0.0;
            std::istringstream in(vkw_pass_times());
            for (std::string line; std::getline(in, line);)
            {
                Row q;
                const size_t t = line.find('\t');
                q.name = line.substr(0, t);
                if (sscanf(line.c_str() + t, "%lf %lf %lf %lf %lf", &q.n, &q.ms, &q.least, &q.worst, &q.mb) != 5)
                    continue;
                sum += q.ms * q.n; // (ms: the middle one of a single run's)
                rows.push_back(q);
            }
            std::sort(rows.begin(), rows.end(), [](const Row &x, const Row &y) { return x.ms * x.n > y.ms * y.n; });
            json list = json::array();
            for (const Row &q : rows)
            {
                list.push_back({{"pass", q.name}, {"ms", q.ms * q.n / k}, {"n", q.n / k}, {"once", q.ms}, {"least", q.least}, {"worst", q.worst}, {"target_mb", q.mb / k}});
                snprintf(buf, sizeof(buf), "gpu pass %7.2f ms %5.1f x  worst %6.1f  targets %5.1f MB  %.150s", q.ms * q.n / k, q.n / k, q.worst, q.mb / k, q.name.c_str());
                Log::line(buf);
            }
            r["passes"] = list;
            snprintf(buf, sizeof(buf), "gpu passes: %.1f ms in %d passes (each holds an empty submit's time), %d frames, at %.0f%%", sum / k,
                     (int)rows.size(), (int)k, renderScaleNow * 100.0f);
        }
        w.walls.clear(), w.sum.clear();
        r["message"] = buf;
        Log::line(buf);
        return Status::Done;
#else
        fail("gpu: the browser build's (here: perf, knockout)");
#endif
    }
    if (n == "sweep") return SAT_OWN
    {
        if (a.frame == 0)
        {
            if (sweepActive)
                fail("sweep: a sweep is already running");
            a.scratch["before"] = sweepsCompleted;
            startKnockoutSweep();
            if (!sweepActive)
                fail("sweep: unavailable (no GPU timestamps?)");
            return Status::Pending;
        }
        if (sweepsCompleted == a.scratch["before"].get<int>())
            return Status::Pending;
        r = json::parse(lastSweepRecordJson);
        r["message"] = "sweep: " + std::to_string(r["knockout_sweep"]["steps"].size()) + " steps, baseline " +
                       std::to_string(r["knockout_sweep"]["baseline"]["total"].get<double>()) + " ms";
        return Status::Done;
    }();

    if (n == "satstats") return SAT_OWN
    {
        const std::string sub = lower(pos(0));
        // Apply any configuration flags on every subcommand.
        if (a.frame == 0)
        {
            float magV = NAN;
            int elevIdx = -1, magMode = -1, grpMode = -1, instIdx = -1, tabIdx = -1, metIdx = -1, xAx = -1;
            if (c.has("mag")) magV = (float)c.num("mag", 7.0);
            if (c.has("elev"))
            {
                const int e = (int)std::round(c.num("elev", 20.0));
                elevIdx = (e >= 30) ? 3 : (e >= 20 ? 2 : (e >= 10 ? 1 : 0));
            }
            if (c.has("mode"))
            {
                const std::string m = lower(c.str("mode"));
                magMode = (m == "sky" || m == "sky_gated" || m == "eye") ? 1 : 0;
            }
            if (c.has("group"))
            {
                const std::string g = lower(c.str("group"));
                grpMode = (g == "cat" || g == "category") ? 1 : 0;
            }
            if (c.has("inst"))
            {
                const std::string k = lower(c.str("inst"));
                instIdx = (k == "wide") ? 1 : (k == "deep" ? 2 : (k == "allsky" || k == "all" ? 3 : 0));
            }
            if (c.has("tab"))
            {
                const std::string t = lower(c.str("tab"));
                tabIdx = (t == "time" || t == "curve") ? 1 : (t == "dist" || t == "distribution" ? 2 : 0);
            }
            if (c.has("metric"))
            {
                const std::string m = lower(c.str("metric"));
                metIdx = (m == "trails" || m == "trail") ? 1 : (m == "nsb" ? 2 : 0);
            }
            if (c.has("xaxis"))
            {
                const std::string x = lower(c.str("xaxis"));
                xAx = (x == "sun" || x == "el") ? 1 : 0;
            }
            satStatsConfigure(magV, elevIdx, magMode, grpMode, instIdx, tabIdx, metIdx, xAx);
            if (sub == "open")
            {
                satStatsChrome.open = true;
                uiVisible = true;
            }
            else if (sub == "close")
            {
                satStatsChrome.open = false;
                r["satstats"] = satStatsJson();
                return Status::Done;
            }
            else if (sub == "pin")
            {
                satStatsPinBaseline(lower(pos(1)) == "clear" || lower(pos(1)) == "off");
            }
            else if (sub == "sweep")
            {
                const std::string m = lower(pos(1));
                int sm = (m == "night") ? 1 : (m == "24h" ? 2 : ((m == "solstice" || m == "solstices") ? 3 : 0));
                satStatsStartSweep(sm);
            }
            const json was = satStatsJson(); // (a round that is under way is of a moment before this command: the next one)
            a.scratch["start_gen"] = was.value("live_gen", (uint64_t)0) + (was.value("round_under_way", false) ? 1 : 0);
        }

        satStatsWant(4);
        const json cur = satStatsJson();
        if (sub == "sweep" && lower(pos(1)) != "live")
        {
            if (cur["sweep"]["running"].get<bool>() && a.frame < (phoneRest() ? 6000 : 400))
                return Status::Pending;
        }
        else
        {
            if (cur.value("live_gen", (uint64_t)0) <= a.scratch["start_gen"].get<uint64_t>() && a.frame < 120)
                return Status::Pending;
        }

        if (sub == "export")
        {
            const std::string fmt = lower(pos(1));
            std::string path, err;
            const bool ok = (fmt == "json") ? satStatsExportJson(path, err) : satStatsExportCsv(path, err);
            if (!ok)
                fail("satstats export: " + err);
            r["path"] = path;
            r["message"] = "exported " + path;
        }
        r["satstats"] = satStatsJson();
        if (!r.contains("message"))
        {
            const auto &live = r["satstats"]["live"];
            r["message"] = "visible=" + std::to_string(live.value("visible", 0)) + " sunlit=" +
                           std::to_string(live.value("sunlit", 0)) + " sweep=" +
                           std::to_string(r["satstats"]["sweep"].value("completed", 0)) + "/" +
                           std::to_string(r["satstats"]["sweep"].value("total", 0));
        }
        return Status::Done;
    }();

    fail("unknown command '" + n + "' (try `help`)");
}

// ─── The ~ console ────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::ensureConsoleRunner()
{
    if (harnessRunner_)
        return;
    // A normal session: a runner of its own, in real time, never exiting on its own.
    harness::Options &o = harness::options();
    o.exitWhenDone = false;
    o.fixedDt = 0.0f;
    char stamp[32];
    std::time_t tt = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d_%H%M%S", std::localtime(&tt));
    o.outDir = (fs::path(exeDir_) / "harness_runs" / (std::string("console_") + stamp)).string();
    harnessRunner_ = new harness::Runner();
    std::string err;
    if (!harnessRunner_->begin(err))
        harnessRunner_->consoleEcho("  ERROR: " + err);
    else
        harnessRunner_->consoleEcho("run folder: " + harnessRunner_->runDir());
}

bool SatelliteSim::consoleKey(int key, int action)
{
    if (!consoleOpen_)
    {
        if (key == GLFW_KEY_GRAVE_ACCENT && action == GLFW_PRESS)
        {
            consoleOpen_ = true;
            if (fpsMode)
                fpsSet(false, FpsWhy::Window); // a text entry wants the pointer: menu mode
            ensureConsoleRunner();
            return true;
        }
        return false;
    }
    if (action != GLFW_PRESS && action != GLFW_REPEAT)
        return true; // releases of keys pressed while typing must not reach the game either
    switch (key)
    {
    case GLFW_KEY_ESCAPE:
    case GLFW_KEY_GRAVE_ACCENT:
        if (action == GLFW_PRESS)
            consoleOpen_ = false;
        break;
    case GLFW_KEY_BACKSPACE:
        if (!consoleInput_.empty())
            consoleInput_.pop_back();
        break;
    case GLFW_KEY_ENTER:
    case GLFW_KEY_KP_ENTER:
        if (!consoleInput_.empty())
        {
            std::string err;
            if (!harnessRunner_->enqueueText(consoleInput_, "console", err))
                harnessRunner_->consoleEcho("  ERROR: " + err);
            if (consoleHistory_.empty() || consoleHistory_.back() != consoleInput_)
                consoleHistory_.push_back(consoleInput_);
            consoleInput_.clear();
            consoleHistIdx_ = -1;
        }
        break;
    case GLFW_KEY_UP:
        if (!consoleHistory_.empty())
        {
            consoleHistIdx_ = consoleHistIdx_ < 0 ? (int)consoleHistory_.size() - 1 : std::max(0, consoleHistIdx_ - 1);
            consoleInput_ = consoleHistory_[consoleHistIdx_];
        }
        break;
    case GLFW_KEY_DOWN:
        if (consoleHistIdx_ >= 0)
        {
            ++consoleHistIdx_;
            if (consoleHistIdx_ >= (int)consoleHistory_.size())
            {
                consoleHistIdx_ = -1;
                consoleInput_.clear();
            }
            else
                consoleInput_ = consoleHistory_[consoleHistIdx_];
        }
        break;
    default:
        break;
    }
    return true;
}

void SatelliteSim::onChar(GLFWwindow *, unsigned int cp)
{
    if (textEdit_.id != 0)
    {
        // A focused text field (SatelliteSimUI.cpp "Text fields"): printable ASCII only (the font is ASCII).
        if (cp >= 32 && cp < 127)
        {
            textEditDropSel(); // typing replaces the selection
            textEdit_.ensureCaret = true;
            if (textEdit_.buf.size() < textEdit_.maxLen)
            {
                textEdit_.buf.insert(textEdit_.buf.begin() + std::clamp(textEdit_.caret, 0, (int)textEdit_.buf.size()), (char)cp);
                ++textEdit_.caret;
            }
            textEdit_.t0 = glfwGetTime();
        }
        return;
    }
    if (!consoleOpen_ || cp == '`' || cp == '~')
        return; // the toggle key's own character
    if (cp >= 32 && cp < 127 && consoleInput_.size() < 400)
        consoleInput_ += (char)cp;
}

// ─── Terrain probe (harness `probe`) ──────────────────────────────────────────────────────────────
struct TerrainProbePC
{
    glm::mat4 skyView;
    glm::vec4 cam;    // fovY, aspect, pixel x, pixel y
    glm::vec4 screen; // full-res size
    glm::vec4 obsECEFDir;
};
static_assert(sizeof(TerrainProbePC) <= 128, "push constant floor");
static constexpr VkDeviceSize kProbeBytes = (8 + 64) * sizeof(glm::vec4);

void SatelliteSim::createTerrainProbe(VulkanContext &ctx)
{
    VkDescriptorSetLayoutBinding b[5] = {};
    b[0] = {0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[1] = {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[2] = {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[3] = {3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    b[4] = {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 5;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(ctx.device, &li, nullptr, &probeDescLayout);
    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3},
                                  {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.poolSizeCount = 3;
    pi.pPoolSizes = ps;
    pi.maxSets = 1;
    vkCreateDescriptorPool(ctx.device, &pi, nullptr, &probeDescPool);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = probeDescPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &probeDescLayout;
    vkAllocateDescriptorSets(ctx.device, &ai, &probeDescSet);

    ctx.createBuffer(kProbeBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                     VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, probeBuf, probeMem);
    vmaMapMem(ctx.device, probeMem, 0, kProbeBytes, 0, &probeMapped);
    memset(probeMapped, 0, (size_t)kProbeBytes);

    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(TerrainProbePC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    // (With the clipmap, the ground as drawn: the streamed tiles' where they are.)
    const VkDescriptorSetLayout sl[2] = {probeDescLayout, tcSetLayout};
    probeClip = SAT_TERRAIN_STREAM && tcSet && terrainClipActive();
    pli.setLayoutCount = probeClip ? 2 : 1;
    pli.pSetLayouts = sl;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pr;
    vkCreatePipelineLayout(ctx.device, &pli, nullptr, &probePipeLayout);
    VkShaderModule mod = ctx.loadShader(probeClip ? "shaders/terrain_probe_clip.comp.spv" : "shaders/terrain_probe.comp.spv");
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main",
                nullptr};
    ci.layout = probePipeLayout;
    if (vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &probePipeline) != VK_SUCCESS)
        probePipeline = VK_NULL_HANDLE;
    vkDestroyShaderModule(ctx.device, mod, nullptr);
}

void SatelliteSim::recordTerrainProbe(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!probeRequested || !probePipeline)
        return;
    probeRequested = false;
    // Descriptors every time: sceneDepthView is recreated on resize. The previous frame's use of
    // this set has completed (single frame in flight, fence waited at the top of the frame).
    VkSampler elevS = earthElevSampler ? earthElevSampler : noiseSampler;
    VkImageView elevV = earthElevView ? earthElevView : noiseTexView;
    VkSampler specS = earthSpecSampler ? earthSpecSampler : noiseSampler;
    VkImageView specV = earthSpecView ? earthSpecView : noiseTexView;
    VkDescriptorImageInfo elev{elevS, elevV, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo spec{specS, specV, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo depth{sceneDepthSampler, sceneDepthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorBufferInfo ubo{cloudParamsBuf, 0, sizeof(GpuCloudParams)};
    VkDescriptorBufferInfo out{probeBuf, 0, kProbeBytes};
    VkWriteDescriptorSet w[5] = {};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, probeDescSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &elev, nullptr, nullptr};
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, probeDescSet, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &spec, nullptr, nullptr};
    w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, probeDescSet, 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &ubo, nullptr};
    w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, probeDescSet, 3, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth, nullptr, nullptr};
    w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, probeDescSet, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &out, nullptr};
    frameSafeUpdateDescriptorSets(ctx.device, 5, w, 0, nullptr);

    TerrainProbePC pc{};
    pc.skyView = camera.viewMatrix();
    pc.cam = glm::vec4(glm::radians(camera.fovYDeg), (float)ctx.swapExtent.width / (float)ctx.swapExtent.height,
                       probePx.x, probePx.y);
    pc.screen = glm::vec4((float)ctx.swapExtent.width, (float)ctx.swapExtent.height, 0.0f, 0.0f);
    pc.obsECEFDir = glm::vec4(obsDir, obsHeightOffset);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, probePipeline);
    const VkDescriptorSet sets[2] = {probeDescSet, tcSet};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, probePipeLayout, 0, probeClip ? 2 : 1, sets, 0, nullptr);
    vkCmdPushConstants(cmd, probePipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(pc), &pc);
    vkCmdDispatch(cmd, 1, 1, 1);
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &mb, 0, nullptr, 0,
                         nullptr);
}

void SatelliteSim::destroyTerrainProbe(VkDevice device)
{
    if (probePipeline)
        vkDestroyPipeline(device, probePipeline, nullptr);
    if (probePipeLayout)
        vkDestroyPipelineLayout(device, probePipeLayout, nullptr);
    if (probeDescPool)
        vkDestroyDescriptorPool(device, probeDescPool, nullptr);
    if (probeDescLayout)
        vkDestroyDescriptorSetLayout(device, probeDescLayout, nullptr);
    if (probeBuf)
    {
        vmaUnmapMem(device, probeMem);
        vkDestroyBuffer(device, probeBuf, nullptr);
        vmaFreeMem(device, probeMem, nullptr);
    }
    probePipeline = VK_NULL_HANDLE;
    probePipeLayout = VK_NULL_HANDLE;
    probeDescPool = VK_NULL_HANDLE;
    probeDescLayout = VK_NULL_HANDLE;
    probeBuf = VK_NULL_HANDLE;
}
