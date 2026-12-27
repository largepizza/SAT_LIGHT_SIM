#pragma once
// A phone's launch plumes: what the launches' list (SatelliteSimLaunches.cpp) and the passes (SatelliteSimPhonePlumes.cpp) share.
#include "SatelliteSim.h"
#include "Launches.h"

#include <future>
#include <unordered_map>

// A launch's exhaust, made once on a worker from its parcels (launch::Parcel, ~6 KB each): each parcel's path at the same
// kAges ages, a twelfth of that memory, and read without a search.
struct PhoneTrail
{
    static constexpr int kAges = 36;
    static constexpr double kA0 = 0.25, kStep = 0.4; // age(j) = kA0 (2^(kStep j) - 1): 0 .. 4096 s
    struct State // one parcel at one age
    {
        glm::vec3 off;               // from where it left, m (Earth-fixed)
        float sig, cond, sweep;
    };
    struct Parcel
    {
        double t0;                   // s after lift-off
        glm::dvec3 p0;               // Earth-fixed, m
        float dt, area, albedo, len; // s; cross-section, m^2 (kappa x mass); m
        float along;                 // the trail's length up to here as it was emitted, m: the billows' place on it
        float ageEnd;
        glm::vec3 tint;
        int16_t stream;              // < 0: a puff
        uint8_t stage, ground, turb;
    };
    std::vector<Parcel> parcels;     // by emission time in each stream
    std::vector<State> states;       // kAges a parcel
    int puffs = 0;                   // of them on the ground
    static PhoneTrail from(const std::vector<launch::Parcel> &ps);
    bool at(size_t i, double age, State &s) const
    {
        if (!(age >= 0.0) || age > (double)parcels[i].ageEnd)
            return false;
        const float x = std::min(std::log2((float)(age / kA0) + 1.0f) / (float)kStep, (float)kAges - 1.001f);
        const int j = (int)x;
        const float f = x - (float)j;
        const State &a = states[i * kAges + (size_t)j], &b = states[i * kAges + (size_t)j + 1];
        s = {a.off + f * (b.off - a.off), a.sig + f * (b.sig - a.sig), a.cond + f * (b.cond - a.cond), a.sweep + f * (b.sweep - a.sweep)};
        return true;
    }
};

struct SatelliteSim::PhonePlumes
{
    static constexpr int kYoung = 9;
    static constexpr double kYoungAge[kYoung] = {0.0, 0.06, 0.18, 0.4, 0.9, 1.8, 3.5, 6.0, 10.0}; // the knots behind a burning engine, s
    static constexpr uint32_t kMost = 384; // pieces a frame
    struct Trail
    {
        PhoneTrail t;
        std::future<PhoneTrail> job;
        bool ready = false;
        float appear = 1.0f, growth = 0.0f, dispersal = 0.0f;
        double coarse = 1.0; // the pieces' length x: grows while this launch has more of them than its share
        uint32_t seen = 0;
    };
    std::unordered_map<uint64_t, Trail> trails;
    // A launch in view this frame
    struct View
    {
        Trail *trail;
        double tau, t2, range;
        uint64_t seed;
        int streaks, stage;    // the burning stage, -1: none
        glm::dvec3 rocket;     // Earth-fixed
        glm::dvec3 nozzle[kYoung];
        bool nozzleOk[kYoung];
        int pieces = 0, knots = 0; // drawn; asked for (the state's)
    };
    std::vector<View> views;
    uint32_t frame = 0;

    struct Piece // phone_plume.vert / .frag (std430)
    {
        glm::vec4 p0, p1;      // the ends from the eye (ENU, m; stretched by flat.w along flat.xyz), w the radius there (1 sigma, m)
        glm::vec4 c0, c1;      // sunlight it scatters toward the eye a unit of optical depth; w x the multiple scattering's share
        glm::vec4 i0, i1;      // light from all round (sky, engines); w how much of what is behind stays, however thick it is
        glm::vec4 k;           // the ends' cross-section a metre (m^2/m; a puff: the whole, in x), the ends' place along the trail (m)
        glm::vec4 b;           // a direction across it; w < 0: a puff
        glm::vec4 h;           // the ends' billows
        glm::vec4 flat;        // old exhaust high up spreads sideways: its up, and how many times wider than high it is
        glm::vec4 q0, q1;      // the quad: its ends on the picture (tangents) and half-widths there (q0.w < 0: all of the picture); seed
    };
    static_assert(sizeof(Piece) == 192);
    std::vector<Piece> pieces; // the fine picture's first
    uint32_t fine = 0;         // how many of them
    float cover = 0.0f;        // screens they cover, summed
    float wideScale = 1.0f;    // the part of the wide picture's width that is used
    VkRect2D rect{};           // of the screen
    bool ready = false;
    double planMs = 0.0, visitMs = 0.0;

    struct Target
    {
        VkImage img[2]{};
        VmaAllocation mem[2]{};
        VkImageView view[2]{};
        VkFramebuffer fb = VK_NULL_HANDLE;
        VkExtent2D size{};
    } target[2]; // fine, wide
    VkImage noise = VK_NULL_HANDLE;
    VmaAllocation noiseMem = VK_NULL_HANDLE;
    VkImageView noiseView = VK_NULL_HANDLE;
    VkSampler noiseSampler = VK_NULL_HANDLE, smooth = VK_NULL_HANDLE;
    VkRenderPass pass = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout[2]{};
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set[3]{}; // the pieces'; the layer's, by which of its two pictures the sky has
    VkPipelineLayout layout[2]{};
    VkPipeline draw = VK_NULL_HANDLE, lay = VK_NULL_HANDLE;
    VkBuffer buf = VK_NULL_HANDLE;
    VmaAllocation mem = VK_NULL_HANDLE;
    void *mapped = nullptr;
    VkImageView depthOf = VK_NULL_HANDLE, skyOf = VK_NULL_HANDLE;
    glm::vec4 ev[3]{}, evOf{0.0f}; // the tone curve turned round (phone_plume_lay.frag), and the settings it was made for
};
