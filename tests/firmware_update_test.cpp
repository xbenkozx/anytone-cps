// Headless test of the firmware update (anytone-lib/src/firmware_update.cpp) against a simulated bootloader: in memory,
// with faults injected into the exchange, and through a pseudo-terminal that the real serial port code opens.
// No radio is touched.
//
// Usage: firmware-update-test [case ...]         no argument runs every case; "list" prints their names
//        firmware-update-test package <x.spi>    update a simulated radio with a vendor package and compare its flash
//        firmware-update-test make <dir>         write a small package (pkg.spi, pkg.CDI, pkg.CDD) for tests/firmware_cli/run.sh
//        firmware-update-test serve <x.spi> [--model M] [--hardware H]
//                                                a simulated radio on a pseudo-terminal, for tests/firmware_cli/run.sh
// Build: cmake -B build -DANYTONE_BUILD_TESTS=ON && cmake --build build --target firmware-update-test
//        ctest --test-dir build/tests --output-on-failure -R firmware-update

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QMap>
#include <QSet>
#include <cstdio>
#include <functional>
#include "firmware_update.h"

#if defined(Q_OS_UNIX)
#include <atomic>
#include <csignal>
#include <poll.h>
#include <termios.h>
#include <thread>
#include <unistd.h>
#if defined(Q_OS_MACOS)
#include <util.h>
#else
#include <pty.h>
#endif
#endif

using namespace Anytone;
using namespace Anytone::FirmwareUpdate;

static int g_failures = 0, g_checks = 0, g_skipped = 0;
#define CHECK(cond, msg) do { g_checks++; if(!(cond)){ g_failures++; \
    fprintf(stderr, "FAIL: %s (%s) at line %d\n", QString(msg).toLocal8Bit().constData(), #cond, __LINE__); } } while(0)

static constexpr quint32 FlashBase = 0x08000000;

static quint32 le32(const QByteArray &b, int at){
    return quint32(uchar(b[at])) | quint32(uchar(b[at + 1])) << 8 | quint32(uchar(b[at + 2])) << 16 | quint32(uchar(b[at + 3])) << 24;
}
static void putLe32(QByteArray &b, int at, quint32 v){
    for(int i = 0; i < 4; i++) b[at + i] = char(v >> (8 * i));
}

// ---------------------------------------------------------------------------------------------------------------
// Packages in the layout of the vendor's files (.spi 51 bytes, .CDI 278 bytes, .CDD the image)

struct PackageFiles { QByteArray spi, cdi, cdd; };

static PackageFiles makePackage(const QString &model = QStringLiteral("D878UV2"), const QString &hardware = QStringLiteral("V100"),
                                int size = 40 * BlockSize, quint32 start = AppBase){
    PackageFiles p;
    p.cdd = QByteArray(size, '\0');
    quint32 x = 12345;                                  // fixed pseudo-random fill, so that no two blocks look alike
    for(int i = 0; i < size; i++){ x = x * 1664525u + 1013904223u; p.cdd[i] = char(x >> 24); }
    putLe32(p.cdd, 0, 0x20015858);                      // initial stack pointer
    putLe32(p.cdd, 4, (start + 0x41) | 1);              // reset vector, Thumb

    const QByteArray model6 = model.left(6).leftJustified(6, ' ').toLatin1(), model2 = model.mid(6).leftJustified(2, ' ').toLatin1();
    p.spi = QByteArray(51, ' ');
    p.spi.replace(0, 6, QByteArray("\x20\x00\x00\x00\x01\x00", 6));
    putLe32(p.spi, 6, quint32(size));
    putLe32(p.spi, 10, 0);
    p.spi.replace(14, 6, model6);
    p.spi.replace(20, 2, model2);
    p.spi.replace(22, 4, hardware.toLatin1());
    p.spi.replace(26, 6, model6);
    p.spi.replace(32, 2, model2);
    p.spi.replace(42, 4, hardware.toLatin1());
    p.spi[50] = '\0';

    p.cdi = QByteArray(278, '\0');
    p.cdi.replace(0, 6, model6);
    p.cdi.replace(6, 8, QByteArray("_1G.bin\0", 8));
    for(int i = 14; i < 256; i++) p.cdi[i] = ' ';
    putLe32(p.cdi, 256, start);
    putLe32(p.cdi, 260, quint32(size));
    p.cdi[270] = 1;
    return p;
}

static FirmwarePackage parsed(const PackageFiles &f){
    FirmwarePackage p;
    QString error;
    CHECK(FirmwarePackage::parse(f.spi, f.cdi, f.cdd, p, error), error);
    return p;
}

// ---------------------------------------------------------------------------------------------------------------
// The simulated bootloader: a byte stream parser with the flash behind it. It checks every frame on its own, with
// its own arithmetic, and records every complete command it parsed.

class FakeBootloader {
public:
    QString model = QStringLiteral("D878UV2"), hardware = QStringLiteral("V100");
    QByteArray identification_override;
    bool in_update_mode = true;
    bool deny_end = false;
    int never_ack_block = -1;
    QSet<int> lose_first_ack, nak_first, late_first_ack;

    QByteArray flash = QByteArray(int(FlashEnd - FlashBase), char(0xff));
    QList<QByteArray> commands;
    int bad_frames = 0, stray_bytes = 0;
    bool ended = false;
    QByteArray late;                                    // replies that arrive after the host gave up waiting

    int frames() const { int n = 0; for(const QByteArray &c : commands) if(c.size() == 40) n++; return n; }

    QByteArray feed(const QByteArray &in){
        QByteArray out;
        if(!in_update_mode) return out;
        rx += in;
        for(;;){
            if(rx.isEmpty()) break;
            const uchar c = uchar(rx[0]);
            if(c == 'U'){
                if(rx.size() < 6 && QByteArray("UPDATE").startsWith(rx)) break;
                if(rx.startsWith("UPDATE")){ rx.remove(0, 6); commands << QByteArray("UPDATE"); out.append(char(0x06)); continue; }
            }else if(c == 0x02){
                rx.remove(0, 1);
                commands << QByteArray(1, 0x02);
                out.append(identification_override.isEmpty() ? identification() : identification_override);
                continue;
            }else if(c == 0x01){
                if(rx.size() < 40) break;
                const QByteArray f = rx.left(40);
                rx.remove(0, 40);
                commands << f;
                out.append(frame(f));
                continue;
            }else if(c == 0x18){
                rx.remove(0, 1);
                commands << QByteArray(1, 0x18);
                if(!deny_end){ ended = true; out.append(char(0x06)); }
                continue;
            }
            rx.remove(0, 1);
            stray_bytes++;
        }
        return out;
    }

private:
    QByteArray rx;
    QMap<int, int> attempts;

    QByteArray identification() const {
        return QByteArray(1, 'I') + model.toLatin1().leftJustified(8, '\0') + hardware.toLatin1() + QByteArray(1, 0x06);
    }
    // 0x01, address (4, LE), 32 data bytes, sum (2, LE), 0x06
    QByteArray frame(const QByteArray &f){
        quint32 sum = 0;
        for(int i = 1; i <= 36; i++) sum += uchar(f[i]);
        const quint16 given = quint16(uchar(f[37]) | uchar(f[38]) << 8);
        const quint32 address = le32(f, 1);
        if(uchar(f[39]) != 0x06 || given != quint16(sum) || address < AppBase || address + BlockSize > FlashEnd || address % BlockSize){
            bad_frames++;
            return QByteArray(1, 0x15);
        }
        const int block = int((address - AppBase) / BlockSize);
        const int attempt = ++attempts[block];
        if(block == never_ack_block) return QByteArray();
        if(nak_first.contains(block) && attempt == 1) return QByteArray(1, 0x15);
        flash.replace(int(address - FlashBase), BlockSize, f.mid(5, BlockSize));
        if(lose_first_ack.contains(block) && attempt == 1) return QByteArray();
        if(late_first_ack.contains(block) && attempt == 1){ late.append(char(0x06)); return QByteArray(); }
        return QByteArray(1, 0x06);
    }
};

// The exchange in memory. A reply that arrives late sits in the input buffer: flush() discards it, the next exchange()
// would hand it out as its own answer.
class FakeLink : public UpdateLink {
public:
    explicit FakeLink(FakeBootloader &b) : boot(b) {}
    FakeBootloader &boot;
    int exchanges = 0, flushes = 0;
    QByteArray exchange(const QByteArray &tx, int expect, int) override {
        exchanges++;
        const QByteArray stale = boot.late;             // arrives while this exchange waits, ahead of the real answer
        boot.late.clear();
        QByteArray reply = stale + boot.feed(tx);
        if(expect > 0 && reply.size() > expect) reply.truncate(expect);
        return reply;
    }
    void flush(int) override { flushes++; boot.late.clear(); }
};

// The flash holds the image, zero padded to whole blocks, and nothing else was touched.
static bool flashEquals(const FakeBootloader &b, const FirmwarePackage &p){
    const int at = int(p.start - FlashBase);
    QByteArray expected = p.image;
    expected.append(QByteArray((BlockSize - expected.size() % BlockSize) % BlockSize, '\0'));
    return b.flash.mid(at, expected.size()) == expected
        && b.flash.left(at) == QByteArray(at, char(0xff))
        && b.flash.mid(at + expected.size()) == QByteArray(b.flash.size() - at - expected.size(), char(0xff));
}

// ---------------------------------------------------------------------------------------------------------------
// Cases

static void casePackage(){
    const PackageFiles good = makePackage();
    FirmwarePackage p;
    QString error;
    CHECK(FirmwarePackage::parse(good.spi, good.cdi, good.cdd, p, error), error);
    CHECK(p.model == "D878UV2", p.model);
    CHECK(p.hardware == "V100", p.hardware);
    CHECK(p.start == AppBase, QString::number(p.start, 16));
    CHECK(p.image == good.cdd, "image");
    CHECK(p.blocks() == 40, QString::number(p.blocks()));

    // the original D878UV has no second model character
    const PackageFiles uv = makePackage("D878UV");
    FirmwarePackage q;
    CHECK(FirmwarePackage::parse(uv.spi, uv.cdi, uv.cdd, q, error), error);
    CHECK(q.model == "D878UV", q.model);

    struct Bad { const char *what; std::function<void(PackageFiles &)> mutate; const char *message; };
    const Bad bad[] = {
        {"short .spi",          [](PackageFiles &f){ f.spi.chop(1); },                                  ".spi file: 50 bytes"},
        {"long .CDI",           [](PackageFiles &f){ f.cdi.append('x'); },                              ".CDI file: 279 bytes"},
        {"model copies differ", [](PackageFiles &f){ f.spi[26] = 'X'; },                                "two copies"},
        {"hardware copies",     [](PackageFiles &f){ f.spi[42] = '9'; },                                "two copies"},
        {"no model",            [](PackageFiles &f){ f.spi.replace(14, 8, QByteArray(8, ' ')); f.spi.replace(26, 8, QByteArray(8, ' ')); }, "no model"},
        {"CDI of another model", [](PackageFiles &f){ f.cdi[0] = 'X'; },                                ".CDI file is for"},
        {"sizes differ",        [](PackageFiles &f){ putLe32(f.cdi, 260, 40 * 32 + 32); },              "says 1280 bytes, the .CDI file 1312"},
        {"short .CDD",          [](PackageFiles &f){ f.cdd.chop(1); },                                  ".CDD file: 1279 bytes"},
        {"long .CDD",           [](PackageFiles &f){ f.cdd.append('x'); },                              ".CDD file: 1281 bytes"},
    };
    for(const Bad &b : bad){
        PackageFiles f = makePackage();
        b.mutate(f);
        FirmwarePackage out;
        QString why;
        CHECK(!FirmwarePackage::parse(f.spi, f.cdi, f.cdd, out, why), QString("accepted: %1").arg(QString(b.what)));
        CHECK(why.contains(b.message), QString("%1: message was '%2'").arg(QString(b.what), why));
    }
}

static void caseImage(){
    const FirmwarePackage good = parsed(makePackage());
    CHECK(checkImage(good).isEmpty(), checkImage(good));

    struct Bad { const char *what; std::function<void(FirmwarePackage &)> mutate; const char *message; };
    const Bad bad[] = {
        {"into the bootloader", [](FirmwarePackage &p){ p.start = 0x08003fe0; },                         "bootloader"},
        {"at address zero",     [](FirmwarePackage &p){ p.start = 0; },                                  "bootloader"},
        {"not block aligned",   [](FirmwarePackage &p){ p.start = AppBase + 16; },                       "multiple of 32"},
        {"past the flash",      [](FirmwarePackage &p){ p.start = FlashEnd - 32; },                      "do not fit"},
        {"stack not in RAM",    [](FirmwarePackage &p){ p.image[3] = char(0x80); },                      "stack pointer"},
        {"reset not Thumb",     [](FirmwarePackage &p){ p.image[4] = char(p.image[4] & ~1); },           "Thumb"},
        {"reset outside",       [](FirmwarePackage &p){ putLe32(p.image, 4, 0x09000001); },              "inside the image"},
        {"empty",               [](FirmwarePackage &p){ p.image.clear(); },                              "empty"},
        {"no vector table",     [](FirmwarePackage &p){ p.image = QByteArray(4, 'x'); },                 "shorter than a vector table"},
    };
    for(const Bad &b : bad){
        FirmwarePackage p = good;
        b.mutate(p);
        const QString why = checkImage(p);
        CHECK(!why.isEmpty(), QString("accepted: %1").arg(QString(b.what)));
        CHECK(why.contains(b.message), QString("%1: message was '%2'").arg(QString(b.what), why));
    }
}

// Frames worked out by hand: sum = address bytes + data bytes, little endian.
//   0x08004000, 32 x 0x00:  0x00 + 0x40 + 0x00 + 0x08 = 0x0048                      -> 48 00
//   0x08004020, 0x00..0x1f: 0x20 + 0x40 + 0x00 + 0x08 = 0x68, data 496 = 0x1f0      -> 58 02
//   0x080e3620, 32 x 0xaa:  0x20 + 0x36 + 0x0e + 0x08 = 0x6c, data 32 * 170 = 0x1540 -> ac 15
static void caseFrame(){
    CHECK(blockFrame(0x08004000, QByteArray(32, '\0')) == QByteArray::fromHex("0100400008" + QByteArray(64, '0') + "480006"),
          "zero block at the application base");

    QByteArray ramp;
    for(int i = 0; i < 32; i++) ramp.append(char(i));
    CHECK(blockFrame(0x08004020, ramp) == QByteArray::fromHex("0120400008" "000102030405060708090a0b0c0d0e0f101112131415161718191a1b1c1d1e1f" "580206"),
          "ramp at 0x08004020");

    CHECK(blockFrame(0x080e3620, QByteArray(32, char(0xaa))) == QByteArray::fromHex("0120360e08" + QByteArray(64, 'a') + "ac1506"),
          "0xaa block near the end of the flash");
}

static void caseUpdate(){
    FakeBootloader boot;
    FakeLink link(boot);
    const FirmwarePackage p = parsed(makePackage());
    QList<int> done;
    const QString error = run(link, p, [&](int block, int blocks){ done << block; CHECK(blocks == 40, QString::number(blocks)); });
    CHECK(error.isEmpty(), error);
    CHECK(flashEquals(boot, p), "the flash holds the image and nothing else");
    CHECK(boot.ended, "the end of the transfer was sent");
    CHECK(boot.bad_frames == 0, QString::number(boot.bad_frames));
    CHECK(boot.stray_bytes == 0, QString::number(boot.stray_bytes));
    CHECK(boot.commands.size() == 2 + 40 + 1, QString::number(boot.commands.size()));
    CHECK(boot.commands.value(0) == "UPDATE", "first command");
    CHECK(boot.commands.value(1) == QByteArray(1, 0x02), "second command");
    CHECK(boot.commands.last() == QByteArray(1, 0x18), "last command");
    for(int i = 0; i < 40; i++) CHECK(le32(boot.commands.value(2 + i), 1) == AppBase + 32u * i, QString("frame %1 address").arg(i));
    QList<int> every;
    for(int i = 1; i <= 40; i++) every << i;
    CHECK(done == every, "progress runs from 1 to 40 once each");
    CHECK(link.flushes == 0, "nothing to flush on a clean run");
}

// 101 bytes: the last block is padded with zeros
static void caseShortBlock(){
    FakeBootloader boot;
    FakeLink link(boot);
    const FirmwarePackage p = parsed(makePackage("D878UV2", "V100", 3 * BlockSize + 5));
    CHECK(p.blocks() == 4, QString::number(p.blocks()));
    const QString error = run(link, p);
    CHECK(error.isEmpty(), error);
    CHECK(boot.frames() == 4, QString::number(boot.frames()));
    CHECK(flashEquals(boot, p), "image plus zero padding");
}

// An acknowledgement that never comes is asked for again, the same block, up to three times in all.
static void caseAckLost(){
    FakeBootloader boot;
    boot.lose_first_ack = {0, 7, 39};
    FakeLink link(boot);
    const FirmwarePackage p = parsed(makePackage());
    const QString error = run(link, p);
    CHECK(error.isEmpty(), error);
    CHECK(boot.frames() == 43, QString::number(boot.frames()));
    CHECK(link.flushes == 3, QString::number(link.flushes));
    CHECK(flashEquals(boot, p), "image after three resends");
    CHECK(boot.ended, "ended");
}

static void caseNak(){
    FakeBootloader boot;
    boot.nak_first = {5};
    FakeLink link(boot);
    const FirmwarePackage p = parsed(makePackage());
    const QString error = run(link, p);
    CHECK(error.isEmpty(), error);
    CHECK(boot.frames() == 41, QString::number(boot.frames()));
    CHECK(boot.bad_frames == 0, "the NAK was injected, the frame was good");
    CHECK(flashEquals(boot, p), "image after a refused block");
}

// The late reply is discarded before the block is sent again, not taken for the answer to the next frame.
static void caseLateAck(){
    FakeBootloader boot;
    boot.late_first_ack = {10};
    FakeLink link(boot);
    const FirmwarePackage p = parsed(makePackage());
    const QString error = run(link, p);
    CHECK(error.isEmpty(), error);
    CHECK(link.flushes == 1, QString::number(link.flushes));
    CHECK(boot.late.isEmpty(), "late reply discarded");
    CHECK(boot.frames() == 41, QString::number(boot.frames()));
    CHECK(flashEquals(boot, p), "image");
}

static void caseGiveUp(){
    FakeBootloader boot;
    boot.never_ack_block = 6;
    FakeLink link(boot);
    const FirmwarePackage p = parsed(makePackage());
    const QString error = run(link, p);
    CHECK(error.contains("block 7 of 40"), error);
    CHECK(error.contains("0x080040c0"), error);
    CHECK(error.contains("3 tries"), error);
    CHECK(error.contains("partial image"), error);
    CHECK(boot.frames() == 6 + 3, QString::number(boot.frames()));
    CHECK(!boot.ended, "the transfer was not ended");
}

static void caseWrongRadio(){
    for(int variant = 0; variant < 3; variant++){
        FakeBootloader boot;
        if(variant == 0) boot.model = "D890UV";
        if(variant == 1) boot.model = "D878UV";             // the original D878UV is another radio than the D878UVII
        if(variant == 2) boot.hardware = "V200";
        FakeLink link(boot);
        const FirmwarePackage p = parsed(makePackage());
        const QString error = run(link, p);
        CHECK(error.contains("refused, nothing was written"), error);
        CHECK(error.contains(variant == 2 ? "V200" : (variant == 0 ? "D890UV" : "'D878UV'")), error);
        CHECK(boot.commands.size() == 2, QString("variant %1: %2 commands").arg(variant).arg(boot.commands.size()));
        CHECK(boot.frames() == 0, "no block was sent");
        CHECK(boot.flash == QByteArray(boot.flash.size(), char(0xff)), "flash untouched");
    }
}

static void caseNotInUpdateMode(){
    FakeBootloader boot;
    boot.in_update_mode = false;
    FakeLink link(boot);
    const QString error = run(link, parsed(makePackage()));
    CHECK(error.contains("did not accept UPDATE"), error);
    CHECK(error.contains("PTT and PF3"), error);
    CHECK(link.exchanges == 1, QString::number(link.exchanges));
}

static void caseShortIdentification(){
    FakeBootloader boot;
    boot.identification_override = QByteArray("ID878\x06", 6);
    FakeLink link(boot);
    const QString error = run(link, parsed(makePackage()));
    CHECK(error.contains("identified itself"), error);
    CHECK(boot.frames() == 0, "no block was sent");
}

static void caseCancel(){
    FakeBootloader boot;
    FakeLink link(boot);
    int done = 0;
    const QString error = run(link, parsed(makePackage()), [&](int, int){ done++; }, [&]{ return done >= 3; });
    CHECK(error.contains("cancelled before block 4 of 40"), error);
    CHECK(boot.frames() == 3, QString::number(boot.frames()));
    CHECK(!boot.ended, "the transfer was not ended");
}

static void caseBadImage(){
    FakeBootloader boot;
    FakeLink link(boot);
    FirmwarePackage p = parsed(makePackage());
    p.image[3] = char(0x80);
    const QString error = run(link, p);
    CHECK(error.contains("nothing was sent"), error);
    CHECK(link.exchanges == 0, "the radio was not even greeted");
}

static void caseEndNotAcknowledged(){
    FakeBootloader boot;
    boot.deny_end = true;
    FakeLink link(boot);
    const QString error = run(link, parsed(makePackage()));
    CHECK(error.contains("end of the transfer"), error);
    CHECK(boot.frames() == 40, QString::number(boot.frames()));
}

static void caseIdentify(){
    FakeBootloader boot;
    boot.model = "D890UV";
    boot.hardware = "V101";
    FakeLink link(boot);
    RadioId id;
    const QString error = identify(link, id);
    CHECK(error.isEmpty(), error);
    CHECK(id.model == "D890UV", id.model);
    CHECK(id.hardware == "V101", id.hardware);
    CHECK(id.raw.size() == 14, QString::number(id.raw.size()));
    CHECK(boot.commands.size() == 2 && boot.frames() == 0, "identify sends UPDATE and the identification request, nothing else");
}

// The real port code against the simulated bootloader on the other end of a pseudo-terminal.
static void caseSerial(){
#if defined(Q_OS_UNIX)
    int master = -1, slave = -1;
    char name[128] = {0};
    if(openpty(&master, &slave, name, nullptr, nullptr) != 0){ printf("  skipped: no pseudo-terminal\n"); g_skipped++; return; }
    termios raw;
    tcgetattr(slave, &raw);
    cfmakeraw(&raw);
    tcsetattr(slave, TCSANOW, &raw);

    FakeBootloader boot;
    boot.lose_first_ack = {3};
    std::atomic<bool> stop{false};
    std::thread radio([&]{
        while(!stop){
            pollfd p{master, POLLIN, 0};
            if(poll(&p, 1, 20) <= 0 || !(p.revents & POLLIN)) continue;
            char buf[512];
            const ssize_t n = read(master, buf, sizeof buf);
            if(n <= 0) continue;
            const QByteArray reply = boot.feed(QByteArray(buf, int(n)));
            if(!reply.isEmpty() && write(master, reply.constData(), size_t(reply.size())) != reply.size()) break;
        }
    });

    QString error;
    SerialUpdateLink link;
    const FirmwarePackage p = parsed(makePackage("D878UV2", "V100", 10 * BlockSize));
    if(link.open(QString::fromLocal8Bit(name), error, 115200)){
        const QString failed = run(link, p);
        CHECK(failed.isEmpty(), failed);
    }else{
        printf("  skipped: %s\n", qPrintable(error));
        g_skipped++;
    }
    stop = true;
    radio.join();
    close(master);
    close(slave);
    if(error.isEmpty()){
        CHECK(boot.frames() == 11, QString("10 blocks and one resend, got %1").arg(boot.frames()));
        CHECK(boot.bad_frames == 0, QString::number(boot.bad_frames));
        CHECK(boot.stray_bytes == 0, QString::number(boot.stray_bytes));
        CHECK(boot.ended, "the end of the transfer reached the radio");
        CHECK(flashEquals(boot, p), "flash after the update through the serial port");
    }
#else
    printf("  skipped: needs a Unix pseudo-terminal\n");
    g_skipped++;
#endif
}

struct TestCase { const char *name; void (*run)(); };
static const TestCase kCases[] = {
    {"package", casePackage}, {"image", caseImage}, {"frame", caseFrame}, {"update", caseUpdate}, {"short-block", caseShortBlock},
    {"ack-lost", caseAckLost}, {"nak", caseNak}, {"late-ack", caseLateAck}, {"give-up", caseGiveUp}, {"wrong-radio", caseWrongRadio},
    {"not-in-update-mode", caseNotInUpdateMode}, {"short-identification", caseShortIdentification}, {"cancel", caseCancel},
    {"bad-image", caseBadImage}, {"end-not-acknowledged", caseEndNotAcknowledged}, {"identify", caseIdentify}, {"serial", caseSerial},
};

// A vendor package through the whole exchange into the simulated flash.
static int runPackage(const QString &spi){
    FirmwarePackage p;
    QString error;
    if(!FirmwarePackage::load(spi, p, error)){ fprintf(stderr, "%s\n", qPrintable(error)); return 2; }
    const QString bad = checkImage(p);
    CHECK(bad.isEmpty(), bad);
    FakeBootloader boot;
    boot.model = p.model;
    boot.hardware = p.hardware;
    FakeLink link(boot);
    error = run(link, p);
    CHECK(error.isEmpty(), error);
    CHECK(flashEquals(boot, p), "the simulated flash holds the image");
    CHECK(boot.bad_frames == 0, QString::number(boot.bad_frames));
    printf("%s %s: %d blocks at 0x%08x, %d checks, %d failures\n", qPrintable(p.model), qPrintable(p.hardware), p.blocks(), p.start, g_checks, g_failures);
    return g_failures ? 1 : 0;
}

// A package on disk for the shell test of the CLI: model D878UV2, hardware V100, 40 blocks.
static int writePackage(const QString &dir){
    const PackageFiles f = makePackage();
    const QList<QPair<QString, QByteArray>> files = {{"pkg.spi", f.spi}, {"pkg.CDI", f.cdi}, {"pkg.CDD", f.cdd}};
    for(const auto &file : files){
        QFile out(QDir(dir).filePath(file.first));
        if(!out.open(QIODevice::WriteOnly) || out.write(file.second) != file.second.size()){ fprintf(stderr, "cannot write %s\n", qPrintable(out.fileName())); return 2; }
    }
    return 0;
}

#if defined(Q_OS_UNIX)
static volatile std::sig_atomic_t g_stop = 0;
static void onTerminate(int){ g_stop = 1; }

// The simulated radio for the shell test of the CLI: prints the name of its port, answers like the bootloader until the
// transfer has ended or SIGTERM comes, then prints what it saw.
static int serve(const QStringList &args){
    FirmwarePackage p;
    QString error;
    if(!FirmwarePackage::load(args[0], p, error)){ fprintf(stderr, "%s\n", qPrintable(error)); return 2; }
    FakeBootloader boot;
    boot.model = p.model;
    boot.hardware = p.hardware;
    for(int i = 1; i < args.size(); i += 2){
        if(i + 1 >= args.size() || (args[i] != "--model" && args[i] != "--hardware")){ fprintf(stderr, "bad serve option %s\n", qPrintable(args[i])); return 2; }
        (args[i] == "--model" ? boot.model : boot.hardware) = args[i + 1];
    }
    int master = -1, slave = -1;
    char name[128] = {0};
    if(openpty(&master, &slave, name, nullptr, nullptr) != 0){ fprintf(stderr, "no pseudo-terminal\n"); return 2; }
    termios raw;
    tcgetattr(slave, &raw);
    cfmakeraw(&raw);
    tcsetattr(slave, TCSANOW, &raw);
    signal(SIGTERM, onTerminate);
    signal(SIGINT, onTerminate);
    printf("%s\n", name);
    fflush(stdout);

    int after_end = 0;
    while(!g_stop && after_end < 6){                     // 300 ms after the end of the transfer the radio has said everything
        pollfd pf{master, POLLIN, 0};
        if(poll(&pf, 1, 50) > 0 && (pf.revents & POLLIN)){
            char buf[512];
            const ssize_t n = read(master, buf, sizeof buf);
            const QByteArray reply = n > 0 ? boot.feed(QByteArray(buf, int(n))) : QByteArray();
            if(!reply.isEmpty() && write(master, reply.constData(), size_t(reply.size())) != reply.size()) break;
        }
        if(boot.ended) after_end++;
    }
    printf("frames=%d ended=%d flash=%s bad_frames=%d\n", boot.frames(), boot.ended ? 1 : 0, flashEquals(boot, p) ? "equal" : "different", boot.bad_frames);
    close(master);
    close(slave);
    return 0;
}
#endif

int main(int argc, char **argv){
    QCoreApplication app(argc, argv);
    QStringList wanted;
    for(int i = 1; i < argc; i++) wanted << argv[i];
    if(wanted == QStringList{"list"}){
        for(const TestCase &c : kCases) printf("%s\n", c.name);
        return 0;
    }
    if(wanted.size() == 2 && wanted[0] == "package") return runPackage(wanted[1]);
    if(wanted.size() == 2 && wanted[0] == "make") return writePackage(wanted[1]);
    if(wanted.size() >= 2 && wanted[0] == "serve"){
#if defined(Q_OS_UNIX)
        return serve(wanted.mid(1));
#else
        fprintf(stderr, "serve needs a Unix pseudo-terminal\n");
        return 2;
#endif
    }
    for(const QString &name : wanted){
        bool known = false;
        for(const TestCase &c : kCases) known = known || name == c.name;
        if(!known){ fprintf(stderr, "unknown case '%s' (firmware-update-test list)\n", qPrintable(name)); return 2; }
    }
    for(const TestCase &c : kCases){
        if(!wanted.isEmpty() && !wanted.contains(c.name)) continue;
        const int failed_before = g_failures, checks_before = g_checks;
        c.run();
        printf("%-24s %s (%d checks)\n", c.name, g_failures == failed_before ? "ok" : "FAILED", g_checks - checks_before);
        fflush(stdout);
    }
    printf("%d checks, %d failures, %d skipped\n", g_checks, g_failures, g_skipped);
    return g_failures ? 1 : 0;
}
