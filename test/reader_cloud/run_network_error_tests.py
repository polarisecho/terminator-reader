from pathlib import Path
import importlib.util,subprocess,tempfile
root=Path(__file__).resolve().parents[2]
spec=importlib.util.spec_from_file_location('extract',root/'tool/ui_simulator/run.py')
extract=importlib.util.module_from_spec(spec);spec.loader.exec_module(extract)
s=(root/'src/reader_cloud.cpp').read_text(encoding='utf-8')
code=r'''#include <cassert>
#include <cstring>
#include <cerrno>
#include <cstdio>
#include <initializer_list>
constexpr int MBEDTLS_X509_BADCERT_EXPIRED=1,MBEDTLS_X509_BADCERT_FUTURE=512,MBEDTLS_X509_BADCERT_CN_MISMATCH=4;
constexpr int ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME=0x8001,ESP_ERR_ESP_TLS_CONNECTION_TIMEOUT=0x8006,ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED=0x801a;
constexpr int ESP_ERR_TIMEOUT=0x107,ESP_ERR_NO_MEM=0x101,ESP_ERR_HTTP_EAGAIN=0x7007,ESP_ERR_HTTP_CONNECTION_CLOSED=0x7008;
struct Job{bool overflow=false;int cert_flags=0,tls_code=0,tls_error=0,transport_error=0,socket_error=0;};
'''+extract.function(s,'tls_error_magnitude')+extract.function(s,'network_failure_message')+r'''
int main(){
 Job j;assert(strstr(network_failure_message(&j),"无法连接"));
 j.transport_error=ESP_ERR_TIMEOUT;assert(strstr(network_failure_message(&j),"超时"));
 j.cert_flags=MBEDTLS_X509_BADCERT_FUTURE;assert(strstr(network_failure_message(&j),"日期"));
 j={};j.cert_flags=MBEDTLS_X509_BADCERT_CN_MISMATCH;assert(strstr(network_failure_message(&j),"域名不匹配"));
 j={};j.tls_error=ESP_ERR_ESP_TLS_CANNOT_RESOLVE_HOSTNAME;assert(strstr(network_failure_message(&j),"域名解析"));
 j={};j.socket_error=ETIMEDOUT;assert(strstr(network_failure_message(&j),"超时"));
 j={};j.tls_code=-0x2700;assert(strstr(network_failure_message(&j),"证书验证"));
 j={};j.tls_error=ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED;assert(strstr(network_failure_message(&j),"握手"));
 assert(tls_error_magnitude(0x7280)==0x7280&&tls_error_magnitude(-0x7280)==0x7280);
 for(int code:{0x7280,-0x7280}){j={};j.tls_error=ESP_ERR_MBEDTLS_SSL_HANDSHAKE_FAILED;j.tls_code=code;assert(strstr(network_failure_message(&j),"提前断开"));}
 j={};j.tls_code=0x2700;assert(strstr(network_failure_message(&j),"证书验证"));
 j={};j.transport_error=ESP_ERR_NO_MEM;assert(strstr(network_failure_message(&j),"内存"));
 j={};j.overflow=true;assert(strstr(network_failure_message(&j),"过大"));
 puts("network errors: timeout, DNS, certificate date/name/trust, handshake, memory and response limit passed");
}
'''
with tempfile.TemporaryDirectory() as folder:
 p=Path(folder);(p/'test.cpp').write_text(code,encoding='utf-8')
 subprocess.run(['g++','-std=c++17','-finput-charset=UTF-8','-fexec-charset=UTF-8',str(p/'test.cpp'),'-o',str(p/'test.exe')],check=True)
 subprocess.run([str(p/'test.exe')],check=True)
