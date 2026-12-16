// Firmware update of an AnyTone radio over USB, the exchange the vendor's CPS performs under Tool > Firmware and Icon Update.
//
// The radio has to be in update mode: switched on while holding PTT and PF3, the red LED blinks. The exchange is
// stop-and-wait on the USB serial port:
//
//   host                                                     radio
//   "UPDATE"                                          ->     0x06
//   0x02                                              ->     identification: 'I', model (8), 0x00, hardware version (4)
//   0x01 | address (4, LE) | 32 bytes | sum (2, LE) | 0x06   ->   0x06       once per 32 bytes of the image
//   0x18                                              ->     0x06
//
// `sum` is the 16-bit sum of the four address bytes and the 32 data bytes. The image goes to the MCU's flash from the
// application base (0x08004000); the bootloader below it is not addressed. Afterwards the radio is switched off and on
// again while holding PTT and PF1, which initializes it: the codeplug is gone and has to be written again.
#pragma once

#include <QByteArray>
#include <QString>
#include <functional>
#include <memory>

class QSerialPort;

namespace Anytone {

// A package as the vendor ships it: <name>.spi (model, hardware version, size), <name>.CDI (start address, size) and
// <name>.CDD (the image).
struct FirmwarePackage {
    QString model;          // "D878UV2"
    QString hardware;       // "V100"
    quint32 start = 0;      // address of the first image byte in the MCU's flash
    QByteArray image;       // the .CDD

    // `spi_path` names the .spi file; the .CDI and the .CDD with the same base name must be next to it.
    static bool load(const QString &spi_path, FirmwarePackage &out, QString &error);
    static bool parse(const QByteArray &spi, const QByteArray &cdi, const QByteArray &cdd, FirmwarePackage &out, QString &error);
    int blocks() const;
};

// What the exchange needs from the port.
class UpdateLink {
public:
    virtual ~UpdateLink() = default;
    // Discards what is waiting in the input buffer, sends `tx` (nothing if empty) and returns the reply. With
    // `expect` > 0 the reply is complete when that many bytes have arrived; with 0 it is complete once the line has been
    // quiet for a moment after data. Whatever has arrived when `timeout_ms` is up is returned as well, empty if nothing.
    virtual QByteArray exchange(const QByteArray &tx, int expect, int timeout_ms) = 0;
    // Waits until nothing has arrived for `idle_ms` and discards it: a reply that came too late must not be taken for
    // the answer to the next frame.
    virtual void flush(int idle_ms) = 0;
    // Why the last exchange failed at the port (empty for a reply that simply did not come).
    virtual QString errorString() const { return QString(); }
};

class SerialUpdateLink : public UpdateLink {
public:
    SerialUpdateLink();
    ~SerialUpdateLink() override;
    // The USB port ignores the rate; it is the one the codeplug transfer uses.
    bool open(const QString &port_name, QString &error, int baud = 921600);
    QByteArray exchange(const QByteArray &tx, int expect, int timeout_ms) override;
    void flush(int idle_ms) override;
    QString errorString() const override { return last_error; }
private:
    std::unique_ptr<QSerialPort> port;
    QString last_error;
};

namespace FirmwareUpdate {

constexpr quint32 AppBase = 0x08004000;     // the bootloader sits below
constexpr quint32 FlashEnd = 0x08100000;    // 1 MiB of MCU flash
constexpr int BlockSize = 32;
constexpr int Tries = 3;                    // sends of one block before the update is given up

struct RadioId {
    QString model;          // "D878UV2"
    QString hardware;       // "V100"
    QByteArray raw;         // the reply as it came
};

using Progress = std::function<void(int block, int blocks)>;    // after each acknowledged block
using Cancelled = std::function<bool()>;                        // asked before each block

// Whether the image may be written at all: where it goes and its vector table. Empty means yes.
QString checkImage(const FirmwarePackage &package);
// One block as the radio expects it; `data` is BlockSize bytes.
QByteArray blockFrame(quint32 address, const QByteArray &data);
// "UPDATE" and the identification request, nothing else: the radio's flash is not touched. Returns why it failed,
// empty on success. `id.raw` is set whenever the radio answered.
QString identify(UpdateLink &link, RadioId &id);
// Checks the package, identifies the radio, refuses unless it is the model and hardware version of the package, then
// writes the image and ends the transfer. Returns why it stopped, empty after success. Nothing is written before the
// radio has been identified.
QString run(UpdateLink &link, const FirmwarePackage &package, const Progress &progress = nullptr, const Cancelled &cancelled = nullptr);

}
}
