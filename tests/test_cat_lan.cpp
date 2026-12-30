// The network CAT (src/cat/lan/cat_lan.cpp, wfview's protocol) and who may
// use it: the real server thread on its UDP ports 50001-50003, a fake radio
// that counts PTT and audio, and clients on two loopback addresses. The
// logged-in station is 127.0.0.1; "another computer" is 127.0.0.2.

#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <thread>
#include <vector>

#include "cat/civ_processor.h"
#include "cat/lan/cat_lan.h"
#include "cat/lan/cat_lan_packets.h"

#include "cat_test_db.h"

// cat_lan.cpp names its thread for the log; the GUI's diag_log.c isn't built
// here.
extern "C" const char *diag_set_source(const char *name) { return name; }

namespace {

// ---- fake radio ---------------------------------------------------------------

std::atomic<int>  ptt_on{0};      // keyings from the network: the modem
std::atomic<int>  ptt_off{0};
std::atomic<int>  mic_ptt_on{0};  // set_ptt(true): the radio's microphone
std::atomic<int>  audio_sent{0};
std::atomic<bool> radio_tx{false};  // the radio transmitting
std::atomic<bool> tx_follows{false}; // keying the fake radio puts it in TX
std::atomic<bool> tx_slow_off{false}; // unkeying it leaves radio_tx alone (the BASE reports RX later)

bool  fake_is_rx() { return !radio_tx; }
void  fake_set_ptt(bool on) {
    if (on) mic_ptt_on++; else ptt_off++;
    if (tx_follows) radio_tx = on;
}
// 1C 00 01 from the network keys the modem (the client's audio), not the
// radio's microphone
void  fake_set_modem(bool on) {
    if (on) ptt_on++; else ptt_off++;
    if (tx_follows && (on || !tx_slow_off)) radio_tx = on;
}
bool  fake_tx_info(uint8_t *, float *alc, float *pwr, float *vswr) { *alc = 0; *pwr = 0; *vswr = 1; return false; }
float fake_s_meter() { return -73.0f; }

audio_port_player_t *fake_create_player(uint32_t, uint32_t) { return reinterpret_cast<audio_port_player_t *>(&audio_sent); }
int  fake_player_send(audio_port_player_t *, int16_t *, size_t) { audio_sent++; return 0; }
void fake_player_release(audio_port_player_t *) {}

uint32_t fake_dsp_subscribe(dsp_audio_float_cb_t, uint32_t) { return 1; }
void     fake_dsp_set_active(uint32_t, bool) {}
void     fake_dsp_unsubscribe(uint32_t) {}

uint32_t fake_psd_subscribe(psd_frame_cb_t, uint16_t, uint16_t, void *) { return 1; }
void     fake_psd_set_active(uint32_t, bool) {}
void     fake_psd_chunks(uint32_t, uint16_t) {}
void     fake_psd_unsubscribe(uint32_t) {}

const radio_port_t     radio_port = {&fake_is_rx, &fake_set_ptt, nullptr, &fake_set_modem, nullptr};
const telemetry_port_t telemetry_port = {&fake_tx_info, &fake_s_meter};
const audio_port_t     audio_port = {nullptr, &fake_create_player, &fake_player_send, nullptr,
                                     &fake_player_release, nullptr, nullptr, nullptr};
const dsp_audio_port_t dsp_audio_port = {&fake_dsp_subscribe, &fake_dsp_set_active, &fake_dsp_unsubscribe};
const psd_port_t       psd_port = {&fake_psd_subscribe, &fake_psd_set_active, &fake_psd_chunks, &fake_psd_unsubscribe};
const app_ports_t      ports = {&radio_port, &telemetry_port, &audio_port, &dsp_audio_port, &psd_port};

// ---- a UDP client ----------------------------------------------------------------

constexpr uint16_t CONTROL = 50001, CIV = 50002, AUDIO = 50003;

void settle() { std::this_thread::sleep_for(std::chrono::milliseconds(200)); }

struct Client {
    int      fd;
    uint32_t id;

    Client(const char *ip, uint32_t id_) : id(id_) {
        fd = socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        inet_pton(AF_INET, ip, &a.sin_addr);
        REQUIRE(bind(fd, (sockaddr *)&a, sizeof(a)) == 0);
        timeval tv{0, 300000};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    }
    ~Client() { close(fd); }

    void send(uint16_t port, const void *data, size_t n) {
        sockaddr_in a{};
        a.sin_family      = AF_INET;
        a.sin_port        = htons(port);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        sendto(fd, data, n, 0, (sockaddr *)&a, sizeof(a));
    }

    // Every packet that arrives before a 300 ms gap
    std::vector<std::vector<uint8_t>> replies() {
        std::vector<std::vector<uint8_t>> out;
        uint8_t                           b[2048];
        for (;;) {
            ssize_t n = recv(fd, b, sizeof(b), 0);
            if (n <= 0) break;
            out.emplace_back(b, b + n);
        }
        return out;
    }

    static bool has(const std::vector<std::vector<uint8_t>> &r, size_t size, std::vector<uint8_t> *pkt = nullptr) {
        for (auto &p : r) {
            if (p.size() == size) {
                if (pkt) *pkt = p;
                return true;
            }
        }
        return false;
    }

    void control(uint16_t port, uint16_t type) {
        control_packet_t p{};
        p.len    = sizeof(p);
        p.type   = type;
        p.sentid = id;
        send(port, &p, sizeof(p));
    }

    // fill: what follows the text in each 16-byte field (wfview sends zeros)
    void login(const char *user, const char *pass, bool encode_pass = true, uint8_t fill = 0) {
        login_packet_t p{};
        p.len        = sizeof(p);
        p.sentid     = id;
        p.tokrequest = 0x1234;
        std::memset(p.username, fill, sizeof(p.username));
        std::memset(p.password, fill, sizeof(p.password));
        int     n;
        uint8_t enc[16];
        passcode_encode(user, (int)std::strlen(user), enc, &n);
        std::memcpy(p.username, enc, n);
        if (n < 16) p.username[n] = 0;
        if (encode_pass) {
            passcode_encode(pass, (int)std::strlen(pass), enc, &n);
            std::memcpy(p.password, enc, n);
        } else {
            n = (int)std::strlen(pass);
            std::memcpy(p.password, pass, n);
        }
        if (n < 16) p.password[n] = 0;
        send(CONTROL, &p, sizeof(p));
    }

    // Login's answer: true = accepted, false = refused, nothing = no answer
    int login_answer() {
        std::vector<uint8_t> p;
        if (!has(replies(), LOGIN_RESPONSE_SIZE, &p)) return -1;
        return ((const login_response_packet_t *)p.data())->error == 0 ? 1 : 0;
    }

    void hello() {
        control(CONTROL, 0x03);
        replies();
        control(CONTROL, 0x06);
        replies();
    }

    void token() {
        token_packet_t p{};
        p.len         = sizeof(p);
        p.sentid      = id;
        p.requesttype = 0x02;
        send(CONTROL, &p, sizeof(p));
    }

    // The stream request; by default TX audio as wfview sends it (16 kHz,
    // LPCM 1 channel 16 bit). txrate 0: no TX audio.
    void stream(uint32_t txrate = 16000, uint8_t txcodec = 0x04) {
        static_assert(sizeof(conninfo_packet_t) == CONNINFO_SIZE, "conninfo size");
        conninfo_packet_t p{};
        p.len      = sizeof(p);
        p.sentid   = id;
        p.rxcodec  = 0x04;
        p.rxsample = htonl(16000);
        p.txenable = txrate ? 1 : 0;  // wfview: 1 whenever the radio offers TX audio
        p.txcodec  = txcodec;
        p.txsample = htonl(txrate);
        send(CONTROL, &p, sizeof(p));
    }

    // Any CI-V payload on the CI-V port, wrapped as wfview does
    void civ_payload(const std::vector<uint8_t> &frame) {
        std::vector<uint8_t> b(PING_SIZE + frame.size(), 0);
        ping_packet_t       *h = (ping_packet_t *)b.data();
        h->len     = b.size();
        h->sentid  = id;
        h->reply   = 0xC1;
        h->datalen = frame.size();
        std::memcpy(b.data() + PING_SIZE, frame.data(), frame.size());
        send(CIV, b.data(), b.size());
    }

    void ptt_on_frame() { ptt_frame(0x01); }
    void ptt_off_frame() { ptt_frame(0x00); }

    void ptt_frame(uint8_t on) {
        const uint8_t  frame[] = {0xFE, 0xFE, 0xA4, 0xE0, 0x1C, 0x00, on, 0xFD};
        uint8_t        b[PING_SIZE + sizeof(frame)] = {0};
        ping_packet_t *h = (ping_packet_t *)b;
        h->len     = sizeof(b);
        h->sentid  = id;
        h->reply   = 0xC1;
        h->datalen = sizeof(frame);
        std::memcpy(b + PING_SIZE, frame, sizeof(frame));
        send(CIV, b, sizeof(b));
    }

    void audio_data() {
        uint8_t         b[AUDIO_SIZE + 64] = {0};
        audio_packet_t *h = (audio_packet_t *)b;
        h->len     = sizeof(b);
        h->sentid  = id;
        h->ident   = 0x0080;
        h->datalen = htons(64);
        send(AUDIO, b, sizeof(b));
    }

    // Any CI-V frame on the CI-V port, wrapped as wfview does
    void civ_frame(const std::vector<uint8_t> &frame) {
        std::vector<uint8_t> b(PING_SIZE + frame.size(), 0);
        ping_packet_t       *h = (ping_packet_t *)b.data();
        h->len     = b.size();
        h->sentid  = id;
        h->reply   = 0xC1;
        h->datalen = frame.size();
        std::memcpy(b.data() + PING_SIZE, frame.data(), frame.size());
        send(CIV, b.data(), b.size());
    }

    void retransmit_request(uint16_t port) {
        control_packet_t p{};
        p.len    = sizeof(p);
        p.type   = 0x01;
        p.seq    = 1;
        p.sentid = id;
        send(port, &p, sizeof(p));
    }
};

} // namespace

TEST_CASE("Network CAT: a CI-V frame without data (6 bytes) is answered, as on the serial port", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);

    Client ctrl("127.0.0.1", 0x700), civ("127.0.0.1", 0x701);
    ctrl.hello();
    ctrl.login("root", "root");
    REQUIRE(ctrl.login_answer() == 1);
    ctrl.token();
    ctrl.replies();
    ctrl.stream();
    ctrl.replies();
    civ.control(CIV, 0x03);
    civ.replies();

    // The CI-V frames in the replies (FE FE xx A4 ... FD, to any address)
    auto frames = [&civ]() {
        std::vector<std::vector<uint8_t>> out;
        for (auto &p : civ.replies()) {
            if (p.size() <= PING_SIZE + 5) continue;
            const uint8_t *f = p.data() + PING_SIZE;
            if (f[0] == 0xFE && f[1] == 0xFE && f[3] == 0xA4 && p.back() == 0xFD)
                out.emplace_back(f, f + (p.size() - PING_SIZE));
        }
        return out;
    };

    // 11: read the attenuator -> FE FE E0 A4 11 00 FD (off on a fresh database)
    civ.civ_frame({0xFE, 0xFE, 0xA4, 0xE0, 0x11, 0xFD});
    auto r = frames();
    REQUIRE(r.size() == 1);
    CHECK(r[0] == std::vector<uint8_t>({0xFE, 0xFE, 0xE0, 0xA4, 0x11, 0x00, 0xFD}));

    // Every 6-byte command the serial port answers gets an answer here too
    for (uint8_t cmd : {0x03, 0x04, 0x07, 0x0F, 0x10, 0x11}) {
        civ.civ_frame({0xFE, 0xFE, 0xA4, 0xE0, cmd, 0xFD});
        CHECK(frames().size() == 1);
    }

    // Not a whole frame, or an answer rather than a command: no answer, and
    // nothing read past the data (1A 01 without FD used to read an empty view)
    for (const std::vector<uint8_t> &bad : std::vector<std::vector<uint8_t>>{
             {0xFE, 0xFE, 0xA4, 0xE0, 0x1A, 0x01},       // no FD
             {0xFE, 0xFE, 0xA4, 0xE0, 0x27, 0x15},       // no FD
             {0x00, 0xFE, 0xA4, 0xE0, 0x03, 0xFD},       // no preamble
             {0xFE, 0xFE, 0xA4, 0xE0, 0xFB, 0xFD},       // OK from the client
             {0xFE, 0xFE, 0xA4, 0xE0, 0xFA, 0xFD},       // NG from the client
             {0xFE, 0xFE, 0xE0, 0xA4, 0xFB, 0xFD},       // the radio's OK echoed back
             {0xFE, 0xFE, 0xE0, 0xA4, 0xFA, 0xFD},       // the radio's NG echoed back
             {0xFE, 0xFE, 0xE0, 0xA4, 0x11, 0x00, 0xFD}}) { // the radio's own answer echoed back
        civ.civ_frame(bad);
        CHECK(frames().empty());
    }

    // As the serial port: extra FE preamble bytes are skipped, and the frame
    // ends at the first FD (an FD inside makes the rest a separate, ignored part)
    civ.civ_frame({0xFE, 0xFE, 0xFE, 0xA4, 0xE0, 0x11, 0xFD});
    r = frames();
    REQUIRE(r.size() == 1);
    CHECK(r[0] == std::vector<uint8_t>({0xFE, 0xFE, 0xE0, 0xA4, 0x11, 0x00, 0xFD}));
    civ.civ_frame({0xFE, 0xFE, 0xA4, 0xE0, 0x11, 0xFD, 0x00, 0xFD});
    r = frames();
    REQUIRE(r.size() == 1);
    CHECK(r[0] == std::vector<uint8_t>({0xFE, 0xFE, 0xE0, 0xA4, 0x11, 0x00, 0xFD}));

    ctrl.control(CONTROL, CTL_TYPE_CLOSE);
    settle();
    cat_lan_destruct();
}

TEST_CASE("Network CAT: nothing without the login, and only the logged-in station", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);

    // Another computer, nobody logged in
    {
        Client other("127.0.0.2", 0xA1);
        other.ptt_on_frame();
        settle();
        CHECK(ptt_on == 0);

        other.control(CIV, 0x03);
        CHECK(other.replies().empty());
        other.ptt_on_frame();
        settle();
        CHECK(ptt_on == 0);
    }

    // Wrong password: refused, and no token, stream or CI-V after it
    {
        Client c("127.0.0.2", 0xB1);
        c.hello();
        c.login("root", "wrong");
        CHECK(c.login_answer() == 0);
        c.token();
        CHECK_FALSE(Client::has(c.replies(), TOKEN_SIZE));
        c.stream();
        CHECK_FALSE(Client::has(c.replies(), STATUS_SIZE));
        Client civ("127.0.0.2", 0xB2);
        civ.control(CIV, 0x03);
        CHECK(civ.replies().empty());
        civ.ptt_on_frame();
        settle();
        CHECK(ptt_on == 0);
    }

    // A username with a letter more
    {
        Client c("127.0.0.2", 0xC1);
        c.hello();
        c.login("rootx", "root");
        CHECK(c.login_answer() == 0);
    }

    // The password sent plain is taken, as wfview's server does; close
    // frees the radio for the next station
    {
        Client c("127.0.0.2", 0xD1);
        c.hello();
        c.login("root", "root", false);
        CHECK(c.login_answer() == 1);
        c.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    // The station logs in as wfview does (bytes after the text needn't be
    // zero), opens CI-V and audio, keys the radio and sends audio
    Client ctrl("127.0.0.1", 0xE1), civ("127.0.0.1", 0xE2), audio("127.0.0.1", 0xE3);
    ctrl.hello();
    ctrl.login("root", "root", true, 0xAA);
    REQUIRE(ctrl.login_answer() == 1);
    ctrl.token();
    CHECK(Client::has(ctrl.replies(), TOKEN_SIZE));
    ctrl.stream();
    CHECK(Client::has(ctrl.replies(), STATUS_SIZE));
    civ.control(CIV, 0x03);
    CHECK_FALSE(civ.replies().empty());
    audio.control(AUDIO, 0x03);
    CHECK_FALSE(audio.replies().empty());
    civ.ptt_on_frame();
    audio.audio_data();
    settle();
    CHECK(ptt_on == 1);
    CHECK(audio_sent == 1);

    // While it is logged in, another computer gets nothing
    {
        Client other("127.0.0.2", 0xF1);
        other.control(CONTROL, 0x03);
        CHECK(other.replies().empty()); // no taking over the session
        other.login("root", "root");
        CHECK(other.login_answer() == -1);
        other.ptt_on_frame();
        other.audio_data();
        other.retransmit_request(CONTROL);
        other.retransmit_request(CIV);
        other.retransmit_request(AUDIO);
        CHECK(other.replies().empty()); // no copies of what the station got
        other.control(AUDIO, CTL_TYPE_CLOSE);
        other.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
        CHECK(ptt_on == 1);
        CHECK(audio_sent == 1);
    }

    // Nor does another program on the station's computer, on its own ports
    {
        Client same_pc("127.0.0.1", 0xF2);
        same_pc.ptt_on_frame();
        same_pc.audio_data();
        settle();
        CHECK(ptt_on == 1);
        CHECK(audio_sent == 1);
    }

    // The station still works: the closes above didn't end its session
    civ.ptt_on_frame();
    audio.audio_data();
    settle();
    CHECK(ptt_on == 2);
    CHECK(audio_sent == 2);

    // After the station closes, the radio is free again
    ctrl.control(CONTROL, CTL_TYPE_CLOSE);
    settle();
    {
        Client next("127.0.0.2", 0xF3);
        next.control(CONTROL, 0x03);
        CHECK_FALSE(next.replies().empty());
    }

    cat_lan_destruct();
}

// A client that says are-you-there and goes away before the login (closed,
// its network lost, a probe) must not keep the radio from the next one.
TEST_CASE("Network CAT: a connection given up before the login doesn't block the next client", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);

    Client gone("127.0.0.2", 0xA1);
    gone.control(CONTROL, 0x03);
    CHECK_FALSE(gone.replies().empty());

    // The next one, from another address and port: answered and logged in
    Client next("127.0.0.1", 0xB1);
    next.control(CONTROL, 0x03);
    CHECK(Client::has(next.replies(), CONTROL_SIZE));
    CHECK(gone.replies().empty());
    next.control(CONTROL, 0x06);
    next.replies();
    next.login("root", "root");
    CHECK(next.login_answer() == 1);

    next.control(CONTROL, CTL_TYPE_CLOSE);
    settle();

    // Every session after a close starts as the first one: its packets
    // are numbered from 1 again
    for (uint32_t i = 0; i < 3; i++) {
        Client               again("127.0.0.1", 0xC1 + i);
        std::vector<uint8_t> p;
        again.hello();
        again.login("root", "root");
        REQUIRE(Client::has(again.replies(), LOGIN_RESPONSE_SIZE, &p));
        CHECK(((const login_response_packet_t *)p.data())->error == 0);
        CHECK(((const login_response_packet_t *)p.data())->seq == 1);
        again.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }
    cat_lan_destruct();
}

// ---- TX from the network: released when the client goes away -----------------

namespace {

// A station logged in with its CI-V and audio streams open, as wfview does
struct Station {
    Client ctrl, civ, audio;

    Station(uint32_t id, uint32_t txrate = 16000, uint8_t txcodec = 0x04)
        : ctrl("127.0.0.1", id), civ("127.0.0.1", id + 1), audio("127.0.0.1", id + 2) {
        ctrl.hello();
        ctrl.login("root", "root");
        REQUIRE(ctrl.login_answer() == 1);
        ctrl.token();
        ctrl.replies();
        ctrl.stream(txrate, txcodec);
        ctrl.replies();
        civ.control(CIV, 0x03);
        civ.replies();
        audio.control(AUDIO, 0x03);
        audio.replies();
    }
};

void wait_ms(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// The 1C 00 answer in the CI-V replies: FB, FA (NG) or 0 (none)
uint8_t ptt_answer(Client &civ) {
    const std::vector<uint8_t> ok = {0xFE, 0xFE, 0xE0, 0xA4, 0x1C, 0x00, 0xFB, 0xFD};
    const std::vector<uint8_t> ng = {0xFE, 0xFE, 0xE0, 0xA4, 0xFA, 0xFD};
    for (auto &p : civ.replies()) {
        if (p.size() >= PING_SIZE + ok.size() && std::equal(ok.begin(), ok.end(), p.end() - ok.size())) return 0xFB;
        if (p.size() >= PING_SIZE + ng.size() && std::equal(ng.begin(), ng.end(), p.end() - ng.size())) return 0xFA;
    }
    return 0;
}

// Audio packets every 200 ms for ms milliseconds, as a client in TX sends them
void send_audio_for(Client &audio, int ms) {
    for (int t = 0; t < ms; t += 200) {
        audio.audio_data();
        wait_ms(200);
    }
}

} // namespace

TEST_CASE("Network CAT: a PTT keyed from the network is released when the client goes away", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);
    tx_follows = true;
    radio_tx   = false;

    SECTION("audio keeps it in TX; 3 s without audio packets release it") {
        Station st(0x100);
        st.civ.ptt_on_frame();
        settle();
        REQUIRE(radio_tx);
        send_audio_for(st.audio, 4000); // longer than the 3 s: audio flowing
        CHECK(radio_tx);
        wait_ms(3600);                  // the client stops sending
        CHECK_FALSE(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("the client closing its session releases it at once") {
        Station st(0x200);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
        CHECK_FALSE(radio_tx);
    }

    SECTION("the client closing its audio stream releases it at once") {
        Station st(0x300);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        st.audio.control(AUDIO, CTL_TYPE_CLOSE);
        settle();
        CHECK_FALSE(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("the client unkeying: RX, and nothing more to release") {
        Station st(0x400);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        st.civ.ptt_off_frame();
        settle();
        CHECK_FALSE(radio_tx);
        int offs = ptt_off;
        wait_ms(3600);
        CHECK(ptt_off == offs);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("a TX not keyed from the network (microphone, the radio's apps) is never touched") {
        Station st(0x500);
        int offs = ptt_off;
        radio_tx = true;                // keyed on the radio
        wait_ms(3600);
        CHECK(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
        CHECK(radio_tx);
        CHECK(ptt_off == offs);
        radio_tx = false;
    }

    tx_follows = false;
    radio_tx   = false;
    cat_lan_destruct();
}

TEST_CASE("Network CAT: 1C 00 01 from the network keys the modem, never the radio's microphone", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);
    tx_follows = true;
    radio_tx   = false;

    Station st(0x600);
    int mics = mic_ptt_on, keys = ptt_on;

    st.civ.ptt_on_frame();
    std::vector<uint8_t> ok = {0xFE, 0xFE, 0xE0, 0xA4, 0x1C, 0x00, 0xFB, 0xFD};
    bool answered = false;
    for (auto &p : st.civ.replies())
        if (p.size() >= PING_SIZE + ok.size() && std::equal(ok.begin(), ok.end(), p.end() - ok.size()))
            answered = true;
    CHECK(answered);           // the same answer as before: 1C 00 FB
    CHECK(ptt_on == keys + 1); // the modem
    CHECK(mic_ptt_on == mics); // not the microphone
    CHECK(radio_tx);

    st.audio.audio_data();
    st.civ.ptt_off_frame();
    settle();
    CHECK_FALSE(radio_tx);
    CHECK(mic_ptt_on == mics);

    st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
    settle();
    tx_follows = false;
    radio_tx   = false;
    cat_lan_destruct();
}

TEST_CASE("Network CAT: the radio tells the client it takes TX audio", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);

    Client ctrl("127.0.0.1", 0x900);
    ctrl.hello();
    ctrl.login("root", "root");
    REQUIRE(ctrl.login_answer() == 1);
    ctrl.token();
    std::vector<uint8_t> caps;
    REQUIRE(Client::has(ctrl.replies(), CAPABILITIES_SIZE + RADIO_CAP_SIZE, &caps));
    // wfview: txsample < 2 means "TX is not supported" and it sends no TX audio
    const radio_cap_packet_t *rad = (const radio_cap_packet_t *)(caps.data() + CAPABILITIES_SIZE);
    CHECK(rad->txsample >= 2);

    ctrl.control(CONTROL, CTL_TYPE_CLOSE);
    settle();
    cat_lan_destruct();
}

TEST_CASE("Network CAT: with Network TX audio = Radio mic the radio offers no TX audio", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);
    mgr.p_lan_tx_audio.set(1);

    Client ctrl("127.0.0.1", 0x980);
    ctrl.hello();
    ctrl.login("root", "root");
    REQUIRE(ctrl.login_answer() == 1);
    ctrl.token();
    std::vector<uint8_t> caps;
    REQUIRE(Client::has(ctrl.replies(), CAPABILITIES_SIZE + RADIO_CAP_SIZE, &caps));
    // txsample < 2: wfview sends no TX audio, and its PTT keys the radio's mic
    const radio_cap_packet_t *rad = (const radio_cap_packet_t *)(caps.data() + CAPABILITIES_SIZE);
    CHECK(rad->txsample < 2);
    CHECK(rad->enablea == 0);

    ctrl.control(CONTROL, CTL_TYPE_CLOSE);
    settle();
    mgr.p_lan_tx_audio.set(0);
    cat_lan_destruct();
}

TEST_CASE("Network CAT: TX from the network in the other cases", "[cat][lan]") {
    TestDbGuard     db;
    SettingsManager mgr;
    REQUIRE(store_save<int32_t>(StorageType::GLOBAL, 0, "band_id", 5) == SUCCESS);
    mgr.init_load();
    cfg_set_instance(&mgr);
    civ_set_ports(&ports);
    REQUIRE(cat_lan_init(&ports) == 0);
    tx_follows = true;
    radio_tx   = false;

    SECTION("a client with no TX audio keys the radio's microphone, as before, and is not cut after 3 s") {
        Station st(0xA00, 0);
        int mics = mic_ptt_on, keys = ptt_on;
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFB);
        CHECK(mic_ptt_on == mics + 1);
        CHECK(ptt_on == keys);
        wait_ms(3600);
        CHECK(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE); // the session's end still releases it
        settle();
        CHECK_FALSE(radio_tx);
    }

    SECTION("a microphone key from the network is the client's until it unkeys, as before") {
        Station st(0xA80, 0);
        st.civ.ptt_on_frame();
        settle();
        REQUIRE(radio_tx);
        radio_tx = false;              // the TX ended on the radio (SWR, the hand mic...)
        wait_ms(2500);
        int offs = ptt_off;
        st.civ.ptt_off_frame();        // the client's unkey still clears its PTT
        CHECK(ptt_answer(st.civ) == 0xFB);
        CHECK(ptt_off == offs + 1);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("TX audio in a codec the radio can't play: NG, nothing keyed") {
        Station st(0xB00, 16000, 0x40); // Opus
        int mics = mic_ptt_on, keys = ptt_on;
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFA);
        CHECK(mic_ptt_on == mics);
        CHECK(ptt_on == keys);
        CHECK_FALSE(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("the radio already transmitting for something else: NG, and its TX is left alone") {
        Station st(0xC00);
        radio_tx = true;               // FT8, a voice message, the microphone...
        int offs = ptt_off, keys = ptt_on, mics = mic_ptt_on;
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFA);
        st.audio.audio_data();
        wait_ms(3600);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
        CHECK(radio_tx);
        CHECK(ptt_on == keys);
        CHECK(mic_ptt_on == mics);
        CHECK(ptt_off == offs);
        radio_tx = false;
    }

    SECTION("the PTT key on the radio takes over from a network TX") {
        Station st(0xD00);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        int offs = ptt_off;
        cat_lan_local_ptt();
        st.audio.audio_data();         // audio still flowing
        settle();
        CHECK_FALSE(radio_tx);         // the modem request withdrawn
        CHECK(ptt_off == offs + 1);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("the client closing its CI-V stream releases it at once") {
        Station st(0xE00);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        uint8_t b[OPENCLOSE_SIZE] = {0};
        openclose_packet_t *oc = (openclose_packet_t *)b;
        oc->len    = sizeof(b);
        oc->sentid = 0xE01;
        oc->magic  = MAGIC_CLOSE;
        st.civ.send(CIV, b, sizeof(b));
        st.audio.audio_data();
        settle();
        CHECK_FALSE(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("an unkey sent together with another command still unkeys the modem") {
        Station st(0xF00);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        st.civ.civ_payload({0xFE, 0xFE, 0xA4, 0xE0, 0x1C, 0x00, 0x00, 0xFD, 0xFE, 0xFE, 0xA4, 0xE0, 0x03, 0xFD});
        settle();
        CHECK_FALSE(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("unkey and key again while the BASE still reports the old TX: NG, then keyed once it reports RX") {
        Station st(0x1100);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        tx_slow_off = true;            // the unkey isn't reported yet
        st.civ.ptt_off_frame();
        CHECK(ptt_answer(st.civ) == 0xFB);
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFA);
        int keys = ptt_on;
        radio_tx = false;              // the old TX's end, reported
        tx_slow_off = false;
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFB);
        CHECK(ptt_on == keys + 1);
        send_audio_for(st.audio, 1000);
        CHECK(radio_tx);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("after the PTT key took over, the client's unkey and key don't touch the operator's TX") {
        Station st(0x1200);
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        REQUIRE(radio_tx);
        cat_lan_local_ptt();
        settle();
        radio_tx = true;               // the operator holds the key
        int offs = ptt_off, keys = ptt_on, mics = mic_ptt_on;
        st.civ.ptt_off_frame();
        CHECK(ptt_answer(st.civ) == 0xFB);
        CHECK(ptt_off == offs);        // the operator's PTT is left alone
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFA); // the radio is in TX, not for the network
        CHECK(ptt_on == keys);
        CHECK(mic_ptt_on == mics);
        radio_tx = false;              // the operator lets go: the network may key again
        settle();
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFB);
        CHECK(ptt_on == keys + 1);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("the client's TX audio is played only while the network transmits") {
        Station st(0x1400);
        int played = audio_sent;
        st.audio.audio_data();         // wfview sends it all the time
        st.audio.audio_data();
        settle();
        CHECK(audio_sent == played);   // in RX: not into the codec
        st.civ.ptt_on_frame();
        st.audio.audio_data();
        settle();
        CHECK(audio_sent == played + 1);
        st.civ.ptt_off_frame();
        st.audio.audio_data();
        settle();
        CHECK(audio_sent == played + 1);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
    }

    SECTION("Settings > Network TX audio = Radio mic: a client that sends TX audio keys the microphone") {
        mgr.p_lan_tx_audio.set(1);
        Station st(0x1400);            // asks for TX audio, as wfview always does
        int mics = mic_ptt_on, keys = ptt_on;
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFB);
        CHECK(mic_ptt_on == mics + 1); // the radio's mic/line input
        CHECK(ptt_on == keys);         // not the modem
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
        CHECK_FALSE(radio_tx);
        mgr.p_lan_tx_audio.set(0);
    }

    SECTION("a client that leaves TX audio off (txenable 0) keys the microphone") {
        Station st(0x1300, 0);
        int mics = mic_ptt_on;
        st.civ.ptt_on_frame();
        CHECK(ptt_answer(st.civ) == 0xFB);
        CHECK(mic_ptt_on == mics + 1);
        st.ctrl.control(CONTROL, CTL_TYPE_CLOSE);
        settle();
        CHECK_FALSE(radio_tx);
    }

    tx_follows  = false;
    tx_slow_off = false;
    radio_tx    = false;
    cat_lan_destruct();
}
