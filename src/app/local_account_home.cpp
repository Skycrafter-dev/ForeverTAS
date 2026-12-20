#include "local_account_home.h"
#include <QDir>
#ifdef Q_OS_UNIX
#include <pwd.h>
#include <unistd.h>
#include <vector>
#endif
namespace forevertas::app {
QString SystemVoiceAccountHome(){
#ifdef Q_OS_UNIX
    const auto hint=sysconf(_SC_GETPW_R_SIZE_MAX);
    const auto n=hint>=1024 && hint<=1024*1024?hint:65536;
    std::vector<char> buffer(static_cast<size_t>(n));struct passwd record{};struct passwd *chosen=nullptr;
    if(getpwuid_r(getuid(),&record,buffer.data(),buffer.size(),&chosen)!=0||!chosen||!chosen->pw_dir)return {};
    const auto home=QString::fromLocal8Bit(chosen->pw_dir);
    return QDir::isAbsolutePath(home)?QDir::cleanPath(home):QString{};
#else
    return QDir::homePath();
#endif
}
}
