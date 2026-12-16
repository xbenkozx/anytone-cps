#include "firmware_command.h"

#include <QCryptographicHash>
#include <QDebug>
#include <QSerialPortInfo>
#include <QSet>
#include <QTextStream>
#include "firmware_update.h"

using namespace Anytone;

#define OUT QTextStream(stdout)
static const int kFailed = 1, kRefused = 2;     // the exit codes of anytone-cli besides 0

const char *const kFirmwareUsage =
    "  ports                                            serial ports with their USB vendor:product id\n"
    "  firmware check <pkg.spi>                         read a firmware package and check it, touches nothing\n"
    "  firmware probe <port> [--baud n]                 radio in update mode: ask who it is, writes nothing\n"
    "  firmware flash <port> <pkg.spi> --yes [--baud n] check the package and the radio, then write the firmware\n";

namespace {

struct Flags {
    bool yes = false;
    int baud = 921600;      // the rate of the codeplug transfer; the radio's USB port does not use it
};

// Every argument behind the positional ones is a known flag with its value, none twice: a typo must not be ignored.
bool parseFlags(const QStringList &rest, bool allow_yes, Flags &out){
    QSet<QString> seen;
    for(int i = 0; i < rest.size(); i++){
        const QString &flag = rest[i];
        const bool yes = allow_yes && flag == "--yes";
        if(!yes && flag != "--baud"){ qCritical().noquote() << "unknown argument" << flag; return false; }
        if(seen.contains(flag)){ qCritical().noquote() << flag << "given twice"; return false; }
        seen.insert(flag);
        if(yes){ out.yes = true; continue; }
        if(++i >= rest.size()){ qCritical().noquote() << flag << "needs a value"; return false; }
        bool ok = false;
        out.baud = rest[i].toInt(&ok);
        if(!ok || out.baud < 1200 || out.baud > 4000000){ qCritical().noquote() << "bad --baud" << rest[i] << "(1200 to 4000000)"; return false; }
    }
    return true;
}

// A package that passed every check the firmware update makes before it opens a port.
bool loadPackage(const QString &spi, FirmwarePackage &package){
    QString error;
    if(!FirmwarePackage::load(spi, package, error)){ qCritical().noquote() << error; return false; }
    if(const QString bad = FirmwareUpdate::checkImage(package); !bad.isEmpty()){ qCritical().noquote() << spi << ":" << bad; return false; }
    OUT << QString("package %1 %2: %3 bytes at 0x%4 in %5 blocks, sha256 %6\n").arg(package.model, package.hardware).arg(package.image.size())
        .arg(package.start, 8, 16, QChar('0')).arg(package.blocks()).arg(QString(QCryptographicHash::hash(package.image, QCryptographicHash::Sha256).toHex()));
    return true;
}

int badArguments(){
    qCritical() << "bad arguments";
    fputs(kFirmwareUsage, stderr);
    return kRefused;
}

}

int portsCommand(){
    for(const QSerialPortInfo &p : QSerialPortInfo::availablePorts()){
        const QString id = p.hasVendorIdentifier() && p.hasProductIdentifier()
            ? QString("%1:%2").arg(p.vendorIdentifier(), 4, 16, QChar('0')).arg(p.productIdentifier(), 4, 16, QChar('0')) : QString("    -    ");
        OUT << QString("%1  %2  %3\n").arg(p.systemLocation(), -40).arg(id).arg(p.description());
    }
    return 0;
}

// The radio has to be in update mode (switched on while holding PTT and PF3), not running its application.
int firmwareCommand(const QStringList &a){
    const QString sub = a.value(1);
    Flags flags;
    if(sub == "check" && a.size() == 3){
        FirmwarePackage package;
        return loadPackage(a[2], package) ? 0 : kRefused;
    }
    if(sub == "probe" && a.size() >= 3){
        if(!parseFlags(a.mid(3), false, flags)) return kRefused;
        SerialUpdateLink link;
        QString error;
        if(!link.open(a[2], error, flags.baud)){ qCritical().noquote() << error; return kFailed; }
        FirmwareUpdate::RadioId id;
        error = FirmwareUpdate::identify(link, id);
        if(!id.raw.isEmpty()) OUT << "identification: " << id.raw.toHex(' ') << "\n";
        if(!error.isEmpty()){ qCritical().noquote() << error; return kFailed; }
        OUT << QString("radio in update mode: model '%1', hardware '%2'; nothing was written, switch it off to leave update mode\n").arg(id.model, id.hardware);
        return 0;
    }
    if(sub == "flash" && a.size() >= 4){
        if(!parseFlags(a.mid(4), true, flags)) return kRefused;
        if(!flags.yes){ qCritical() << "refusing to write firmware without --yes"; return kRefused; }
        FirmwarePackage package;
        if(!loadPackage(a[3], package)) return kRefused;
        SerialUpdateLink link;
        QString error;
        if(!link.open(a[2], error, flags.baud)){ qCritical().noquote() << error; return kFailed; }
        OUT << "writing; do not switch the radio off or pull the cable\n";
        int shown = -1;
        error = FirmwareUpdate::run(link, package, [&](int block, int blocks){
            const int percent = block * 20 / blocks * 5;
            if(percent != shown){ shown = percent; OUT << QString("  %1%\n").arg(percent); }
        });
        if(!error.isEmpty()){ qCritical().noquote() << error; return kFailed; }
        OUT << "firmware written. Switch the radio off, then on while holding PTT and PF1, confirm the initialization with the green menu key, set date and time, and write the codeplug again\n";
        return 0;
    }
    return badArguments();
}
