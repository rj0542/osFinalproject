#include "security.h"
#include <sodium.h>
#include <algorithm>
#include <stdexcept>

namespace security {
bool initialize(){ return sodium_init()>=0; }
std::string password_hash(const std::string& password){
    if(password.empty() || password.size()>1024) throw std::invalid_argument("Invalid password");
    char encoded[crypto_pwhash_STRBYTES];
    if(crypto_pwhash_str(encoded,password.c_str(),password.size(),
       crypto_pwhash_OPSLIMIT_INTERACTIVE,crypto_pwhash_MEMLIMIT_INTERACTIVE)!=0)
        throw std::runtime_error("Argon2id hashing failed");
    return encoded;
}
bool password_verify(const std::string& encoded,const std::string& password){
    return crypto_pwhash_str_verify(encoded.c_str(),password.c_str(),password.size())==0;
}
std::string random_token(){
    unsigned char buf[32]; randombytes_buf(buf,sizeof(buf));
    static const char* hex="0123456789abcdef";
    std::string out; out.reserve(64);
    for(auto b:buf){out+=hex[b>>4];out+=hex[b&15];} return out;
}
Key random_key(){ Key k{};randombytes_buf(k.data(),k.size());return k; }
static std::vector<unsigned char> mac_bytes(const std::vector<uint8_t>& data,uint32_t seq){
    std::vector<unsigned char> out={static_cast<unsigned char>(seq>>24),static_cast<unsigned char>(seq>>16),
      static_cast<unsigned char>(seq>>8),static_cast<unsigned char>(seq)};
    out.insert(out.end(),data.begin(),data.end()); return out;
}
std::array<unsigned char,32> sign(const Key& key,const std::vector<uint8_t>& data,uint32_t seq){
    auto input=mac_bytes(data,seq);std::array<unsigned char,32> mac{};
    crypto_auth_hmacsha256(mac.data(),input.data(),input.size(),key.data());return mac;
}
bool verify_mac(const Key& key,const std::vector<uint8_t>& data,uint32_t seq,const std::array<unsigned char,32>& mac){
    auto input=mac_bytes(data,seq);
    return crypto_auth_hmacsha256_verify(mac.data(),input.data(),input.size(),key.data())==0;
}
bool RateLimiter::allow(const std::string& who,double rate,double burst){
    if(rate<=0 || burst<=0) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    auto& s=slots_[who];auto now=std::chrono::steady_clock::now();
    double elapsed=std::chrono::duration<double>(now-s.updated).count();
    s.tokens=std::min(burst,s.tokens+elapsed*rate);s.updated=now;
    if(s.tokens<1) return false; --s.tokens;return true;
}
bool AuthStore::register_user(const std::string& name,const std::string& password){
    if(name.empty()||name.size()>64||password.size()<8) return false;
    auto hash=password_hash(password);
    std::lock_guard<std::mutex> lock(mutex_);
    return users_.emplace(name,User{hash}).second;
}
std::string AuthStore::login(const std::string& name,const std::string& password){
    if(!limiter_.allow(name)) return "";
    std::lock_guard<std::mutex> lock(mutex_);
    auto it=users_.find(name);
    if(it==users_.end() || !password_verify(it->second.hash,password)) return "";
    auto token=random_token();
    sessions_[token]={name,std::chrono::steady_clock::now()+std::chrono::hours(1)};
    return token;
}
bool AuthStore::valid(const std::string& token){
    std::lock_guard<std::mutex> lock(mutex_);
    auto it=sessions_.find(token);
    return it!=sessions_.end() && std::chrono::steady_clock::now()<it->second.expires;
}
void AuthStore::grant(const std::string& name,int group,uint32_t mask){
    std::lock_guard<std::mutex> lock(mutex_);
    permissions_[name][group]=mask;
}
bool AuthStore::authorize(const std::string& token,int group,uint32_t required){
    std::lock_guard<std::mutex> lock(mutex_);
    auto s=sessions_.find(token);
    if(s==sessions_.end()||std::chrono::steady_clock::now()>=s->second.expires) return false;
    auto u=permissions_.find(s->second.username);
    if(u==permissions_.end()) return false;
    auto g=u->second.find(group);
    return g!=u->second.end() && (g->second&required)==required;
}
} // namespace security
