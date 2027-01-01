// Saati yanlış olan Switch'lerde bağlantı kesilmesin diye sertifikanın tarihi denetlenmez.
// libcurl bu denetimi kendisi açtığı için çağrı burada yakalanır (Makefile: -Wl,--wrap).
// Sunucunun kimliği (PeerCa) ve adresi (HostName) eskisi gibi denetlenir.
#include <switch.h>

extern "C" {
Result __real_sslConnectionSetVerifyOption(SslConnection* c, u32 options);

Result __wrap_sslConnectionSetVerifyOption(SslConnection* c, u32 options) {
    return __real_sslConnectionSetVerifyOption(c, options & ~(u32)SslVerifyOption_DateCheck);
}
}
