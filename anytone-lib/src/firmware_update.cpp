#include "firmware_update.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QSerialPort>

namespace Anytone {

namespace {

constexpr int SpiSize = 51, CdiSize = 278;
constexpr int MaxFileSize = 2 * 1024 * 1024;        // the flash is 1 MiB: anything bigger is no firmware package
constexpr char Ack = 0x06, EndOfTransfer = 0x18, Identify = 0x02, BlockCommand = 0x01;

// How long the radio gets to answer, in ms. The vendor documents none of these. The first block may have to wait for a
// flash erase and the end of the transfer for a check of the whole image, so both get a long time; a dead radio costs
// that time once.
constexpr int HandshakeMs = 2000, FirstBlockMs = 20000, BlockMs = 3000, EndMs = 30000;
constexpr int QuietMs = 100;                        // silence that ends a reply of unknown length
constexpr int LateReplyMs = 300;                    // silence that ends the wait for a reply that came too late

quint32 le32(const QByteArray &b, int at){
    return quint32(uchar(b[at])) | quint32(uchar(b[at + 1])) << 8 | quint32(uchar(b[at + 2])) << 16 | quint32(uchar(b[at + 3])) << 24;
}
// Text of a fixed-width field: padding (spaces, NULs) dropped.
QString textField(const QByteArray &b, int at, int length){
    QString s = QString::fromLatin1(b.mid(at, length));
    s.remove(QChar('\0'));
    return s.trimmed();
}
QString hexBytes(const QByteArray &b){
    return b.isEmpty() ? QStringLiteral("nothing") : QString::fromLatin1(b.toHex(' '));
}
QString hexAddress(quint32 a){
    return QStringLiteral("0x%1").arg(a, 8, 16, QLatin1Char('0'));
}

bool readSmallFile(const QString &path, QByteArray &out, QString &error){
    const QFileInfo info(path);
    if(!info.isFile()){ error = QStringLiteral("%1: no such file").arg(path); return false; }
    if(info.size() > MaxFileSize){ error = QStringLiteral("%1: %2 bytes, too big for a firmware package").arg(path).arg(info.size()); return false; }
    QFile f(path);
    if(!f.open(QIODevice::ReadOnly)){ error = QStringLiteral("%1: %2").arg(path, f.errorString()); return false; }
    out = f.readAll();
    return true;
}

// The vendor names the three files alike and the extension differs, in either case.
QString siblingFile(const QString &spi_path, const QString &extension){
    const QFileInfo info(spi_path);
    const QDir dir = info.dir();
    const QString wanted = info.completeBaseName() + QLatin1Char('.') + extension;
    if(dir.exists(wanted)) return dir.filePath(wanted);
    for(const QString &name : dir.entryList(QDir::Files))
        if(name.compare(wanted, Qt::CaseInsensitive) == 0) return dir.filePath(name);
    return QString();
}

}

int FirmwarePackage::blocks() const {
    return (image.size() + FirmwareUpdate::BlockSize - 1) / FirmwareUpdate::BlockSize;
}

bool FirmwarePackage::load(const QString &spi_path, FirmwarePackage &out, QString &error){
    if(QFileInfo(spi_path).suffix().compare(QStringLiteral("spi"), Qt::CaseInsensitive) != 0){
        error = QStringLiteral("%1: give the .spi file of the package").arg(spi_path);
        return false;
    }
    QByteArray spi, cdi, cdd;
    if(!readSmallFile(spi_path, spi, error)) return false;
    const QString cdi_path = siblingFile(spi_path, QStringLiteral("CDI")), cdd_path = siblingFile(spi_path, QStringLiteral("CDD"));
    if(cdi_path.isEmpty()){ error = QStringLiteral("no .CDI file next to %1").arg(spi_path); return false; }
    if(cdd_path.isEmpty()){ error = QStringLiteral("no .CDD file next to %1").arg(spi_path); return false; }
    if(!readSmallFile(cdi_path, cdi, error) || !readSmallFile(cdd_path, cdd, error)) return false;
    return parse(spi, cdi, cdd, out, error);
}

// .spi, 51 bytes: size (LE) at 6, model at 14 and again at 26, hardware version at 22 and again at 42.
// .CDI, 278 bytes: model at 0, start address (LE) at 256, size (LE) at 260.
// Only what the exchange uses is read, and the redundant copies must agree.
bool FirmwarePackage::parse(const QByteArray &spi, const QByteArray &cdi, const QByteArray &cdd, FirmwarePackage &out, QString &error){
    if(spi.size() != SpiSize){ error = QStringLiteral(".spi file: %1 bytes, expected %2").arg(spi.size()).arg(SpiSize); return false; }
    if(cdi.size() != CdiSize){ error = QStringLiteral(".CDI file: %1 bytes, expected %2").arg(cdi.size()).arg(CdiSize); return false; }
    const QString model = textField(spi, 14, 8), hardware = textField(spi, 22, 4);
    if(model.isEmpty() || hardware.isEmpty()){ error = QStringLiteral(".spi file: no model or hardware version"); return false; }
    if(textField(spi, 26, 8) != model || textField(spi, 42, 4) != hardware){
        error = QStringLiteral(".spi file: the two copies of model and hardware version differ");
        return false;
    }
    if(textField(cdi, 0, 6) != model.left(6)){
        error = QStringLiteral(".CDI file is for '%1', the .spi file for '%2'").arg(textField(cdi, 0, 6), model);
        return false;
    }
    const quint32 size = le32(spi, 6);
    if(le32(cdi, 260) != size){
        error = QStringLiteral("the .spi file says %1 bytes, the .CDI file %2").arg(size).arg(le32(cdi, 260));
        return false;
    }
    if(quint32(cdd.size()) != size){
        error = QStringLiteral(".CDD file: %1 bytes, the .spi file says %2").arg(cdd.size()).arg(size);
        return false;
    }
    out.model = model;
    out.hardware = hardware;
    out.start = le32(cdi, 256);
    out.image = cdd;
    return true;
}

SerialUpdateLink::SerialUpdateLink() : port(std::make_unique<QSerialPort>()) {}
SerialUpdateLink::~SerialUpdateLink() = default;

bool SerialUpdateLink::open(const QString &port_name, QString &error, int baud){
    port->setPortName(port_name);
    port->setBaudRate(baud);
    if(!port->open(QSerialPort::ReadWrite)){
        error = QStringLiteral("cannot open %1: %2").arg(port_name, port->errorString());
        return false;
    }
    return true;
}

QByteArray SerialUpdateLink::exchange(const QByteArray &tx, int expect, int timeout_ms){
    last_error.clear();
    if(!port->isOpen()){ last_error = QStringLiteral("port is not open"); return QByteArray(); }
    port->clear(QSerialPort::Input);
    port->readAll();
    if(!tx.isEmpty() && (port->write(tx) != tx.size() || !port->waitForBytesWritten(timeout_ms))){
        last_error = QStringLiteral("write failed: %1").arg(port->errorString());
        return QByteArray();
    }
    QByteArray reply;
    const QDeadlineTimer deadline(timeout_ms);
    while(!deadline.hasExpired()){
        const int wait = reply.isEmpty() ? 50 : QuietMs;
        if(port->waitForReadyRead(wait)){
            reply += port->readAll();
            if(expect > 0 && reply.size() >= expect) break;
        }else if(port->error() != QSerialPort::NoError && port->error() != QSerialPort::TimeoutError){
            last_error = QStringLiteral("read failed: %1").arg(port->errorString());
            break;
        }else if(expect <= 0 && !reply.isEmpty()){
            break;      // quiet for QuietMs after data: the reply is complete
        }
    }
    return reply;
}

void SerialUpdateLink::flush(int idle_ms){
    const QDeadlineTimer cap(10000);                // a radio that never stops talking must not hold the update forever
    while(!cap.hasExpired() && port->waitForReadyRead(idle_ms)) port->readAll();
    port->clear(QSerialPort::Input);
    port->readAll();
}

namespace FirmwareUpdate {

QString checkImage(const FirmwarePackage &package){
    const qint64 size = package.image.size();
    if(size < 8) return QStringLiteral("the image is empty or shorter than a vector table");
    if(package.start % BlockSize) return QStringLiteral("the start address %1 is not a multiple of %2").arg(hexAddress(package.start)).arg(BlockSize);
    if(package.start < AppBase)
        return QStringLiteral("the image starts at %1, below %2 where the bootloader lives").arg(hexAddress(package.start), hexAddress(AppBase));
    if(qint64(package.start) + size > FlashEnd)
        return QStringLiteral("%1 bytes at %2 do not fit in the flash (it ends at %3)").arg(size).arg(hexAddress(package.start), hexAddress(FlashEnd));
    // The application starts from its vector table: initial stack pointer in RAM, reset vector a Thumb address in the image.
    const quint32 sp = le32(package.image, 0), reset = le32(package.image, 4), entry = reset & ~1u;
    if(sp < 0x20000000 || sp > 0x20040000)
        return QStringLiteral("vector table: the initial stack pointer %1 is not in RAM, this is not an application image").arg(hexAddress(sp));
    if(!(reset & 1) || entry < package.start || qint64(entry) >= qint64(package.start) + size)
        return QStringLiteral("vector table: the reset vector %1 is not Thumb code inside the image").arg(hexAddress(reset));
    return QString();
}

QByteArray blockFrame(quint32 address, const QByteArray &data){
    Q_ASSERT(data.size() == BlockSize);
    QByteArray frame;
    frame.reserve(1 + 4 + BlockSize + 2 + 1);
    frame.append(BlockCommand);
    for(int i = 0; i < 4; i++) frame.append(char(address >> (8 * i)));
    frame.append(data);
    quint16 sum = 0;
    for(int i = 1; i < frame.size(); i++) sum = quint16(sum + uchar(frame[i]));      // address and data, not the command byte
    frame.append(char(sum & 0xff));
    frame.append(char(sum >> 8));
    frame.append(Ack);
    return frame;
}

static QString portFault(const UpdateLink &link){
    return link.errorString().isEmpty() ? QString() : QStringLiteral(" (%1)").arg(link.errorString());
}

QString identify(UpdateLink &link, RadioId &id){
    id = RadioId();
    const QByteArray hello = link.exchange(QByteArrayLiteral("UPDATE"), 1, HandshakeMs);
    if(hello != QByteArray(1, Ack)){
        return QStringLiteral("the radio did not accept UPDATE, it answered %1%2. It has to be in update mode: switch it on while holding PTT and PF3, the red LED blinks.")
            .arg(hexBytes(hello), portFault(link));
    }
    id.raw = link.exchange(QByteArray(1, Identify), 0, HandshakeMs);
    // 'I', model (8 bytes, padded with NUL), hardware version (4 bytes): the layout of the identification in programming mode.
    if(id.raw.size() < 13) return QStringLiteral("the radio identified itself with %1, expected at least 13 bytes%2").arg(hexBytes(id.raw), portFault(link));
    id.model = textField(id.raw, 1, 8);
    id.hardware = textField(id.raw, 9, 4);
    return QString();
}

QString run(UpdateLink &link, const FirmwarePackage &package, const Progress &progress, const Cancelled &cancelled){
    if(const QString bad = checkImage(package); !bad.isEmpty()) return QStringLiteral("refused, nothing was sent: %1").arg(bad);

    RadioId id;
    if(const QString failed = identify(link, id); !failed.isEmpty()) return failed;
    if(id.model != package.model || id.hardware != package.hardware){
        return QStringLiteral("refused, nothing was written: the radio says '%1' '%2' (%3), the package is for '%4' '%5'")
            .arg(id.model, id.hardware, hexBytes(id.raw), package.model, package.hardware);
    }

    const QString partial = QStringLiteral("The radio holds a partial image: leave it in update mode and run the update again, or switch it off and on again in update mode (PTT + PF3).");
    const int total = package.blocks();
    for(int block = 0; block < total; block++){
        if(cancelled && cancelled()) return QStringLiteral("cancelled before block %1 of %2. %3").arg(block + 1).arg(total).arg(partial);
        QByteArray data = package.image.mid(block * BlockSize, BlockSize);
        data.append(QByteArray(BlockSize - data.size(), '\0'));     // the last block is padded with zeros
        const quint32 address = package.start + quint32(block) * BlockSize;
        const QByteArray frame = blockFrame(address, data);

        QByteArray reply;
        bool acknowledged = false;
        for(int attempt = 0; attempt < Tries && !acknowledged; attempt++){
            if(attempt > 0) link.flush(LateReplyMs);
            reply = link.exchange(frame, 1, block == 0 ? FirstBlockMs : BlockMs);
            acknowledged = reply == QByteArray(1, Ack);
        }
        if(!acknowledged){
            return QStringLiteral("block %1 of %2 at %3 was not acknowledged in %4 tries, the last answer was %5%6. %7")
                .arg(block + 1).arg(total).arg(hexAddress(address)).arg(Tries).arg(hexBytes(reply), portFault(link), partial);
        }
        if(progress) progress(block + 1, total);
    }

    const QByteArray done = link.exchange(QByteArray(1, EndOfTransfer), 1, EndMs);
    if(done != QByteArray(1, Ack)){
        return QStringLiteral("all %1 blocks were sent but the radio did not acknowledge the end of the transfer, it answered %2%3. Run the update again before switching the radio off.")
            .arg(total).arg(hexBytes(done), portFault(link));
    }
    return QString();
}

}
}
