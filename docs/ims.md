# gStack IMS ve VoNR Tasarımı

Kapsam: gerçek bir telefonun gStack hücresinde IMS'e kaydolup sesli arama yapması için gereken çekirdek ağ, IMS ve hücre davranışı.

Köşeli parantezli kaynaklar bölüm 12'dedir. "Karar" ile işaretli satırlar standartta serbest bırakılmış tasarım seçimleridir. Doğrulanamayan her şey bölüm 11'dedir.

---

## 0. Sonuçlar

| Konu | Sonuç | Dayanak |
|---|---|---|
| Ses yöntemi | Yalnızca VoNR; EPS fallback mümkün değil | Bölüm 4 |
| Zorunlu 5G işlevleri | `ims` DNN'li ikinci PDU oturumu, P-CSCF adresinin PCO ile verilmesi, IMS VoPS biti, dinamik PCF kuralı, 5QI 1 GBR akışı | Bölüm 2, 3 |
| Medya | Ağ sesi çözmez; RTP iki telefon arasında UPF üzerinden geçer | Bölüm 3.4 |
| IPv6 | Gerekmez; IPv4 yeterlidir | Bölüm 2.2 |
| SMS over IMS | Sesli arama için gerekmez | Bölüm 3.6 |
| PLMN | Android'de 001/01; iPhone'da ses için Apple'ın desteklediği bir PLMN yok, 001/01'in çalıştığını yalnızca bir proje belgesi bildirir | Bölüm 5 |
| IMS sunucusu | Kamailio 6.1, sabit commit; P-, I- ve S-CSCF üç ayrı süreç. Çekirdekle Diameter Rx ve Cx konuşur | Bölüm 6 |
| Kimlik doğrulama ve IPsec | `AKAv1-MD5`; ESP `hmac-sha-1-96` / `null`. Android'in varsayılan listesinde ve yakalanmış telefon tekliflerinin hepsinde vardır | Bölüm 2.4, 5.2, 6.4 |

---

## 1. Mimari

### 1.1 Bileşenler

```
            Gm: SIP, IPsec ESP
 UE ══ gNB ══ UPF(ims DNN) ── P-CSCF ── I-CSCF ── S-CSCF
  \\            │                │          \       /
   \\ RTP/RTCP  │ kural          │ Rx         \ Cx /
    \\══════════╡                │             │
    diğer UE    SMF ◄── PCF ◄────┘          HSS (UDM içinde)
```

| Bileşen | Görev | Kaynak |
|---|---|---|
| P-CSCF | UE'nin ilk temas noktası; IPsec ilişkilerinin ağ ucu; REGISTER'ı ev ağı girişine, sonraki istekleri kayıtta öğrenilen S-CSCF'ye iletir; SDP'den QoS yetkisi ister | [23.228 §4.6.1] |
| I-CSCF | Kayıtta S-CSCF seçer; gelen aramada kullanıcının S-CSCF'sini HSS'ten öğrenir | [23.228 §4.6.2] |
| S-CSCF | Kayıt sunucusu (registrar), kimlik doğrulama, oturum durumu, servis tetikleme (iFC) | [23.228 §4.6.3] |
| HSS | IMS kimlikleri, AKA vektörleri, servis profili, S-CSCF adı | [23.228 §Y.0, Ek AA] |
| PCF | P-CSCF'nin medya bilgisini PCC kuralına çevirip SMF'ye verir | [23.503], [29.513 §7.3.3] |

HSS, IMS açısından bağımsız bir işlevdir; UDM ile aynı yerde veya onun parçası olabilir [23.228 §Y.0]. **Karar:** HSS işlevi gStack UDM modülünün içinde, ayrı arayüzle (bölüm 9) yazılır. Anahtar ve SQN'nin tek sahibi UDM olur; ikinci bir abone veritabanı açılmaz.

**Karar:** P-, I- ve S-CSCF üç ayrı Kamailio sürecidir (bölüm 6). Sebep: `CAP_NET_ADMIN` yalnızca P-CSCF'ye gerekir ve her birinin modülleri farklıdır. gStack tek PLMN ve tek ev ağıdır; IBCF, BGCF, MGCF, MRF, SRVCC/ATCF ve dolaşım (S8HR, LBO) kapsam dışıdır.

### 1.2 5GC ile arayüzler

| Arayüz | Uçlar | Standart gerçekleme | gStack'te | Kaynak |
|---|---|---|---|---|
| Rx | PCF – P-CSCF | Diameter, uygulama no 16777236 | Kullanılır. Geriye uyumluluk ve erken kurulumlar için 5GS'te desteklenir | [23.501 §4.4.3], [29.214 §5.1], [29.513 §7.3.2] |
| Cx | I/S-CSCF – HSS | Diameter, uygulama no 16777216 | Kullanılır | [29.229 §6.1] |
| N5 | PCF – P-CSCF | `Npcf_PolicyAuthorization`, HTTP/2 | Yalnızca iç arayüzün anlamı | [23.501 §4.4.3], [29.514] |
| N70 | I/S-CSCF – HSS | `Nhss_ImsUECM`, `Nhss_ImsSDM`, `Nhss_ImsUEAuthentication` | Yalnızca iç arayüzün anlamı | [23.228 Tablo AA.2.2.2-1] |
| Gm | UE – P-CSCF | SIP; 5GS erişiminde değişmez | Kullanılır | [23.228 §Y.0] |

N5/Rx ve N70/Cx aynı işlevin iki kodlamasıdır. **Karar:** PCF ve HSS arayüzleri N5 ve N70 servis anlamlarıyla kurulur (`core-network.md` 8.2); Rx ve Cx mesajlarını bu çağrılara `src/core/dia/` çevirir (6.5).

### 1.3 Kullanıcı düzlemi

- `ims` DNN'inde PDU oturum tipi IP, SSC kipi 1'dir [23.228 §Y.1.0].
- UE ile P-CSCF arasında NAT olmaz [23.228 §Y.5]. IPsec ilişkileri UE'nin gerçek IP adresine bağlıdır [33.203 §7.1].
- **Karar:** IMS için ayrı IP havuzu (`10.46.0.0/16`) ve ayrı TUN (`gstun1`, `10.46.0.1`). P-CSCF bu adreste dinler; ESP'yi Linux çekirdeği (XFRM) bu arayüzde çözer. `masquerade` kuralı yalnızca `internet` havuzuna uygulanır. IMS havuzundan internet havuzuna ve dışarıya yönlendirme nftables ile kapatılır.
- **Karar:** Aynı DNN'deki iki UE arasındaki RTP, TUN'a çıkmadan UPF içinde anahtarlanır: UL PDR ve QER'den geçen paketin hedef IP'si UE IP tablosunda aranır, bulunursa paket hedef oturumun DL PDR'sine girer. Böylece çekirdek yığınına iki geçiş ve iki sistem çağrısı kalkar.
- **Karar (varsayılan akışın kapısı):** `ims` oturumunun varsayılan akışı (QFI 5) yalnızca P-CSCF ile konuşur. UPF'deki UL PDR'sinin süzgeci hedefi `10.46.0.1`, DL PDR'sininki kaynağı `10.46.0.1` olan paketleri geçirir. Hiçbir PDR'ye uymayan paket atılır ve sayılır; DL için bu standart davranıştır [23.501 §5.7.1.5]. İki UE arasındaki ve test sunucusuyla (bölüm 10.1) trafik yalnızca PCF'nin dinamik kuralındaki adres ve portlarla, o arama sürerken geçer. Sebep: UE'deki varsayılan QoS kuralı tüm paketleri QFI 5'e eşleştirir (`core-network.md` 2.6); UPF'de süzgeç olmazsa bir UE, PCF yetkisi olmadan 5QI 5 önceliğiyle başka bir UE'ye trafik gönderebilir.
- Bir medya bileşeninin RTP ve RTCP akışları aynı QoS akışına bağlanır [23.228 §Y.2.2.1].
- `ims` DNN'inin UP güvenlik politikası `internet` ile aynıdır (şifreleme `required`); RTP'yi hava arayüzünde yalnızca bu korur, IPsec yalnızca SIP'i kapsar.

---

## 2. IMS kaydı

### 2.1 Kimlikler

Örnek IMSI `001010000000001`.

| Kimlik | ISIM varsa | ISIM yoksa (USIM'den) | Kaynak |
|---|---|---|---|
| Ev ağı alan adı | EF_DOMAIN | `ims.mnc001.mcc001.3gppnetwork.org` (MNC 3 haneye tamamlanır) | [31.103 §4.2.3], [23.003 §13.2] |
| IMPI | EF_IMPI | `001010000000001@ims.mnc001.mcc001.3gppnetwork.org` | [31.103 §4.2.2], [23.003 §13.3] |
| IMPU | EF_IMPU, ilk kayıt | Geçici: `sip:001010000000001@ims.mnc001.mcc001.3gppnetwork.org` | [31.103 §4.2.4], [23.003 §13.4B], [NG.114 §2.2.1.4] |
| Örnek kimliği | IMEI URN | IMEI URN | [23.003 §13.8], [NG.114 §2.2.1.4] |

- SIM'de ISIM varsa telefon her zaman onu kullanır [24.229 §5.1.1.1A]. ISIM dosyaları ağdaki alan adıyla uyuşmazsa kayıt başarısız olur [DO5G-T §3].
- Geçici IMPU'nun kayıt dışı yordamlar için yasaklı (barred) olması güçlü biçimde önerilir; bu durumda kullanıcı ancak örtük kayıt kümesindeki diğer IMPU'lar ile arama yapar [23.228 §E.3.1].
- Örtük kayıt kümesinde bir `tel` URI bulunmalıdır [NG.114 §2.2.1.6].

**Karar:** Abone başına üç IMPU, HSS'in verdiği sırayla: `sip:+<MSISDN>@<alan adı>` (varsayılan), `tel:+<MSISDN>`, geçici IMPU (yasaklı). Üçü tek örtük kayıt kümesindedir. Sıra anlamlıdır (6.5).

### 2.2 Ön koşul: 5GS kaydı ve PDU oturumu

| # | Yön | Mesaj | Gereken içerik | Kaynak |
|---|---|---|---|---|
| 1 | UE→AMF | REGISTRATION REQUEST | UE's usage setting (0 = voice centric) | [24.501 §9.11.3.55] |
| 2 | AMF→gNB | INITIAL CONTEXT SETUP REQUEST, NAS'sız | Güvenlik anahtarı; bu mesajda NAS-PDU isteğe bağlıdır | [38.413 §9.2.2.1] |
| 3 | AMF↔gNB | UE RADIO CAPABILITY CHECK REQUEST / RESPONSE | IMS Voice Support Indicator | [23.502 §4.2.8a], [38.413 §8.14.2] |
| 4 | AMF→UE | REGISTRATION ACCEPT (DOWNLINK NAS TRANSPORT) | 5GS network feature support, oktet 3 bit 1 `IMS-VoPS-3GPP` = 1 | [24.501 §9.11.3.5] |
| 5 | UE→SMF | PDU SESSION ESTABLISHMENT REQUEST, DNN `ims` | Extended PCO: 0x000C ve/veya 0x0001 (P-CSCF IPv4/IPv6 isteği), 0x0002 (IM CN Subsystem Signalling Flag), destekliyorsa 0x0012 (P-CSCF Re-selection support) | [24.229 §U.2.2.1], [24.008 Tablo 10.5.154] |
| 6 | SMF→UE | PDU SESSION ESTABLISHMENT ACCEPT | Extended PCO 0x000C = `10.46.0.1`; UE yalnızca 0x0001 ile istemiş olsa da adres verilir, çünkü UE ikisinden birini istediğinde SMF P-CSCF adresi vermek zorundadır. Varsayılan QoS kuralının akışı 5QI 5 | [24.501 §6.4.1.3], [NG.114 §4.5.1.1] |

- AMF, IMS VoPS'u yalnızca ağ ve UE kayıt alanında sesi destekliyorsa 1 yapabilir [23.501 §5.16.3.2]. UE yeteneği AS güvenliği kurulmadan alınmamalı ve çekirdeğe iletilmez [38.331 §5.6.1.2]. **Karar:** Bu yüzden abonede IMS etkinse ve UE için saklı ses göstergesi yoksa ilk kayıtta 2–4 sırası kullanılır; gösterge UE bağlamında radyo yeteneğiyle birlikte saklanır ve onunla birlikte silinir (`core-network.md` 1.3); sonraki kayıtlarda REGISTRATION ACCEPT yine 2. mesajın içinde gider. gNB göstergeyi `voiceOverNR` ve ROHC 0x0001 yeteneklerinden üretir (`ran-protocols.md` 6.8.4).
- Bit 0 ise veya UE'nin üst katmanı IMS'in kullanılabilir olduğunu üreticinin belirlediği sürede bildirmezse, "voice centric" ve tek kayıt kipindeki UE N1 kipini kapatır [24.501 §4.3.2, §4.9.2]. Bu yüzden bit 1 iken IMS kaydının gerçekten başarılı olması gerekir.
- UE P-CSCF adresini PCO dışında DHCP, ISIM veya yönetim nesnesinden de alabilir [24.229 §U.2.2.1]; NG.114 PCO'yu ister [NG.114 §2.2.1.2]. **Karar:** Yalnızca PCO.
- **IPv6 gerekliliği:** UE hem IPv4 hem IPv6 desteklemek zorundadır; ağ yalnızca IPv4 verirse #50 döner ve UE IPv4 ile devam eder [NG.114 §4.9]. Ağın IPv6 desteklemesi bu akış için gerekmez. `core-network.md` 2.6'daki IPv4v6 ve IPv6 yanıtları aynen geçerlidir.

### 2.3 SIP kaydı mesaj mesaj

Tüm mesajlar `ims` oturumunun 5QI 5 akışından geçer. Tablo, seçilen yazılımla (bölüm 6) izlenen yolu verir; ölçülen kısmı 6.7'de, standarttan ayrıldığı yerler 6.4'tedir.

| # | Yön | Mesaj | İçerik | Kaynak |
|---|---|---|---|---|
| 1 | UE→P-CSCF, 5060, korumasız | REGISTER | Request-URI = `sip:<alan adı>`; From/To = IMPU; Contact (`+sip.instance`, `+g.3gpp.icsi-ref` = MMTel, `audio`); Expires 600000; Authorization: username = IMPI, realm = alan adı, boş nonce ve response; Security-Client; Require ve Proxy-Require: `sec-agree`; Supported: `path` | [24.229 §5.1.1.2.1, §5.1.1.2.2, §5.2.2.1], [NG.114 §2.2.1.7] |
| 2 | P-CSCF→I-CSCF | REGISTER | Security-Client ve `sec-agree` çıkarılır; Path, Require: `path`, P-Visited-Network-ID, P-Charging-Vector (`icid-value`) ve Authorization'a `integrity-protected="no"` eklenir. Telefonun gönderdiği `integrity-protected` silinir | [24.229 §5.2.2.1, §5.2.2.2] |
| 3 | I-CSCF↔HSS | UAR/UAA | IMPI, IMPU, ziyaret edilen ağ → ilk kayıtta 2001, S-CSCF adı olmadan; I-CSCF kendi tablosundaki tek S-CSCF'yi seçer | [29.228 §6.1.1.1], [24.229 §5.3.1.2], [DENEY] |
| 4 | S-CSCF↔HSS | MAR/MAA | `Digest-AKAv1-MD5` → RAND‖AUTN, XRES, CK, IK | [29.229 §6.3.9–6.3.13] |
| 5 | S-CSCF→P-CSCF | 401 | Tek WWW-Authenticate: `algorithm=AKAv1-MD5`, realm, nonce = base64(RAND‖AUTN), `ck`, `ik`, `qop="auth"`. Yanıt 4 dakika beklenir (`reg-await-auth`) | [24.229 §5.4.1.2.1A, Tablo 7.8.1], [RFC3310 §3.2] |
| 6 | P-CSCF→UE | 401 | `ck` ve `ik` çıkarılır; bunu modül değil betik yapar. Security-Server, P-CSCF'nin seçtiği tek birleşimi taşır: `ipsec-3gpp;prot=esp;mod=trans;alg=hmac-sha-1-96;ealg=null`, `spi-c`, `spi-s`, `port-c`, `port-s`. SA'lar bu anda kurulur | [24.229 §5.2.2.2], [33.203 §7.2], [RFC3329 §2.3.1] |
| 7 | UE→P-CSCF, ESP | REGISTER | UE aynı birleşimle SA'larını kurar. Aynı Call-ID; `response` (2.4); Security-Client ilkiyle aynı; Security-Verify = Security-Server'ın değiştirilmemiş kopyası | [24.229 §5.1.1.5.1], [33.203 §7.2] |
| 8 | P-CSCF→I-CSCF→S-CSCF | REGISTER | Security-Client ve Security-Verify çıkarılır, `integrity-protected="yes"` eklenir; I-CSCF yeniden UAR gönderir, yanıt 2002 ve S-CSCF adıdır | [24.229 §5.2.2.2, §5.3.1.2], [29.228 §6.1.1.1] |
| 9 | S-CSCF↔HSS | SAR/SAA | `response` denetiminden sonra; S-CSCF adı yazılır, servis profili alınır | [24.229 §5.4.1.2.2] |
| 10 | S-CSCF→UE, ESP | 200 | Path, Service-Route, P-Associated-URI (ilk sıradaki varsayılan IMPU), Contact ve verilen süre (2.5) | [24.229 §5.4.1.2.2F, §5.2.2.2] |
| 11 | UE→S-CSCF, ESP | SUBSCRIBE, Event: `reg` | 200 ve ardından NOTIFY (kayıt durumu XML'i) | [24.229 §5.1.1.3], [NG.114 §2.2.1.6], [RFC3680], [RFC6665] |

Telefon, SA kurulduktan sonraki her isteğe Security-Verify ile Require ve Proxy-Require: `sec-agree` koyar; P-CSCF betiği bunları **diyalog içindekiler dahil** her istekten çıkarır [RFC3329 §2.3.1]. Çıkarılmazsa karşı telefon PRACK, UPDATE ve BYE'ı 420 ile reddeder [KAMAILIO-I].

P-CSCF'nin kendi `reg` aboneliği [24.229 §5.2.3] ve sinyalleşme yolu aboneliği [29.214 §4.4.5] kullanılmaz; işlerini 2.6'daki RTR ve ASR yapar, sebebi 6.4'tedir.

Hata yolları:

| Durum | Davranış | Kaynak |
|---|---|---|
| UE'de MAC hatası | UE, boş `response` ve `auts`'suz REGISTER gönderir; S-CSCF yeni sınama gönderir. UE art arda en çok iki geçersiz sınamaya yanıt verir | [24.229 §5.1.1.5.3], [DENEY] |
| UE'de SQN hatası | UE `auts` taşıyan REGISTER gönderir; `response` bulunmayabilir. S-CSCF, HSS'e RAND‖AUTS verir, SQN eşitlenir, yeni 401. **Karar:** betik `auts` parametresini kendisi arar; yalnızca modülün dönüş koduna bakılırsa `response`'u boş veya eksik mesajda AUTS HSS'e gitmez ve SQN hiç eşitlenmez | [24.229 §5.1.1.5.3], [RFC3310 §3.4], [29.229 §6.3.11], [DENEY] |
| `response` yanlış | 403. Önceki kayıt varsa sürer | [24.229 §5.4.1.2.3A], [33.203 §7.3.1.1], [DENEY] |
| IK yanlış türetilmiş | ESP bütünlük denetimi başarısızdır, REGISTER SIP katmanına ulaşmaz | [33.203 §7.3.1.1] |
| UE'nin önerisinde `hmac-sha-1-96` / `null` yok | P-CSCF, UE'nin listesindeki son birleşimi seçer (`hmac-md5-96`, `aes-cbc`, `des-ede3-cbc` dahil). Birleşim listedeyse sırası önemsizdir; bunu 6.2'deki yama sağlar. UE yalnızca `aes-gcm` veya `aes-gmac` sunarsa 401 yine gider ama SA kurulmaz; kayıt tamamlanamaz | [DENEY] |
| REGISTER'da Security-Client yok | `ims.require_ipsec` açıkken 421, `Require: sec-agree` ve Security-Server; Supported'da `sec-agree` varsa 494. Kapalıyken IPsec'siz kayıt (2.4) | [24.229 §5.2.2.1, §5.2.2.2], [RFC3329 §2.3.2], [DENEY] |

MAC ve SQN hatasını bildiren REGISTER, önceki kayıttan geçerli SA varsa o SA'dan, ilk kayıtta korumasız olarak 5060'tan gelir; 401 ile kurulan yeni SA'dan gelmez. Security-Client yeni `spi_uc`, `spi_us` ve `port_uc` taşır [24.229 §5.1.1.5.3], [33.203 §7.3.1.2, §7.3.1.3]. Yanıt, isteğin geldiği yoldan gider.

### 2.4 IMS-AKA ve IPsec

**Özet algoritması.** S-CSCF yalnızca `AKAv1-MD5` önerir. Standart, S-CSCF'nin `AKAv2-SHA-256` ile `AKAv1-MD5`'i birlikte önermesini ister [33.203 §6.1.1]; Kamailio 6.1 `AKAv2-SHA-256`'yı tanımaz (6.4). `AKAv1-MD5` Rel-17 öncesi sürümlerle uyumluluk için korunur [33.203 §6.1.1]. UE, aldığı sınamalar içinde desteklediği en üsttekini seçer [24.229 §5.1.1.5.1]. Özet MD5'tir; parola, ikili biçimdeki RES'tir [RFC3310 §3.3]. `auts` taşıyan REGISTER'da parola boştur [RFC3310 §3.4].

**Vektör üretimi.** RAND, AUTN, XRES, CK, IK [33.102]'deki gibi üretilir [33.203 §6.1.0]. AMF alanının ayırma biti 0'dır: bit 1 olan vektörlerde CK/IK, HSS'ten çıkamaz ve bit 0 olan vektör EPS dışı kullanım içindir [33.401 §6.1.2]. IMS'te IK ve CK, P-CSCF'ye gittiği için AMF alanı `amf_field & 0x7FFF`'tir: yalnızca ayırma biti silinir (varsayılan `0x8000` için `0x0000`). Bit 8–15 karta özgü kullanıma ayrıldığı için korunur [33.102 Ek H].

**SQN.** ISIM kendi anahtarına ve SQN denetimine sahiptir [33.203 §8.1]. ISIM yoksa anahtar ve SQN, USIM ile ortaktır [33.203 §8.2]; 5G-AKA ve IMS-AKA vektörleri aynı sayaçtan verilir. **Karar:** SQN sayacı uygulama başınadır (`usim`, `isim`); ortak durumda ikisi de `usim` sayacını kullanır. Yazma kuralı `core-network.md` 3.3 ile aynıdır.

**IPsec'siz kip.** Bazı telefonlar REGISTER'da Security-Client göndermez; iki ayrı kullanıcı bunu iPhone'da bildirir, biri Samsung'da da görmüştür [DO5G-I]. Standart iki davranışı da tanımlar: güvenlik isteyen P-CSCF 4xx ile reddeder, istemeyen SIP digest yoluna geçer [24.229 §5.2.2.1, §5.2.2.2, §5.2.2.3]. **Karar:** `ims.require_ipsec` (varsayılan açık; `core.yaml`, 6.3):

| | Açık | Kapalı |
|---|---|---|
| Security-Client'lı telefon | IPsec | IPsec |
| Security-Client'sız telefon | 421 veya 494 | Kayıt ve arama 5060'ta, IPsec'siz. 401'de Security-Server yoktur, `integrity-protected` eklenmez. Kimlik doğrulama yine AKA'dır |
| Korumasız porttan gelen diğer istek | 403 | Yalnızca IPsec'siz kaydolmuş IP ve porttan kabul edilir, diğerlerine 403 |

Kapalıyken SIP'i yalnızca hava arayüzündeki UP şifrelemesi korur (1.3); aynı `ims` havuzundaki başka bir UE'nin adresinden sahte istek gelmesini UPF'nin UL kaynak adresi denetimi önler (`core-network.md` 6.4). Ölçülen: açıkken Security-Client'sız REGISTER 421 aldı; kapalıyken IPsec'siz kayıt, telefondan istek ve telefona istek çalıştı [DENEY].

**Güvenlik ilişkileri.**

| Özellik | Değer | Kaynak |
|---|---|---|
| Kip | ESP, transport | [33.203 §6.2, §6.3, Ek H] |
| Algoritma | **Karar:** bütünlük `hmac-sha-1-96` (anahtar IK‖32 sıfır bit), şifreleme `null`. İkisi de Rel-17 listesinde geriye uyumluluk için durur ve seçilen yazılımda vardır. SIP'in gizliliğini hava arayüzündeki UP şifrelemesi sağlar (1.3); IPsec gizliliği P-CSCF politikasıdır | [33.203 §6.2, Ek H, Ek I] |
| Sayı | İki çift = 4 tek yönlü SA: UE istemci portu ↔ P-CSCF sunucu portu, P-CSCF istemci portu ↔ UE sunucu portu | [33.203 §7.1] |
| Taşıma | Aynı SA'lar TCP ve UDP için ortak. Yazılım takım başına 8 XFRM politikası kurar: iki UE portu × iki P-CSCF portu × iki yön; protokole göre ayırmaz. SA yalnızca standardın dört yönü için vardır, `port_uc` ↔ `port_pc` ve `port_us` ↔ `port_ps` politikalarının SA'sı yoktur | [33.203 §7.1], [KAMAILIO], [DENEY] |
| SPI | UE iki, P-CSCF iki SPI seçer; dördü farklı olmak zorundadır (yansıtma saldırısını önler). **Karar:** P-CSCF 2^30 ile 2^30 + 200 000 arasından sırayla verir, başlangıç her açılışta farklıdır (2.5); yazılım UE'nin değerleriyle karşılaştırmaz (6.4). 1–255 ayrılmıştır | [33.203 §7.1, §7.2], [RFC4303 §2.1] |
| Portlar | P-CSCF istemci portları 5100–5163, sunucu portları 6100–6163; 5060 ve 5061 olamaz. Bu portlarda korumasız mesaj alınmaz ve gönderilmez (6.3) | [33.203 §7.1] |
| Korumasız port, P-CSCF | Yalnızca REGISTER ve korumasız mesajlara ilişkin hata mesajları kabul edilir; betik diğer istekleri atar (acil servis kapsam dışıdır) | [33.203 §7.1] |
| Korumasız port, UE | Yalnızca korumasız REGISTER'ın yanıtları, acil servis mesajları ve korumasız mesajlara ilişkin hata mesajları | [33.203 §7.1] |
| Adresler | İlk REGISTER'daki kaynak ve hedef IP | [33.203 §7.1] |
| Tekrar koruması | UE ve P-CSCF'de tüm SA'larda açık olmak zorundadır; P-CSCF'nin penceresi 32 paket (RFC'nin alt sınırı) | [33.203 §6.3], [RFC4303 §3.4.3], [DENEY] |
| Üst sınır | IMPI başına yönde en çok 6 SA | [33.203 §7.1] |

**Karar:** ESP Linux XFRM ile işlenir; SA'ları P-CSCF kurar. Kernel 6.8.0-149'da `CONFIG_XFRM=y`, `CONFIG_XFRM_USER=m`, `CONFIG_INET_ESP=m`, `CONFIG_CRYPTO_SHA1=y` (ölçüm: `grep -E "CONFIG_(XFRM|INET_ESP|CRYPTO_SHA1)" /boot/config-$(uname -r)`). Bu değerler dizüstünün çekirdeğine aittir; Orin NX'in çekirdeğinde `CONFIG_INET_ESP` kapalıdır, `esp4` ve `seqiv` modül olarak derlenir (`orin-nx.md` 2.4). 1300 bayttan uzun SIP istekleri yol MTU'su bilinmiyorsa TCP ile gönderilir [RFC3261 §18.1.1], [24.229 §4.2A]; P-CSCF bu yüzden hem UDP hem TCP dinler. SA kurmak `CAP_NET_ADMIN` ister; bu yetki `gstack-core`'a değil yalnızca P-CSCF'ye verilir.

### 2.5 Yeniden kayıt ve SA değişimi

**Süre.** UE 600 000 s ister; S-CSCF süreyi kısaltabilir, UE de verilen süre 1200 s'den uzunsa bitmeden 600 s önce, değilse yarısında yeniler [24.229 §5.1.1.4.1, §5.4.1.2.2]. İstenen süre aynen verilseydi ilk yenileme 599 400 s (6,9 gün) sonra olurdu.

- **Karar:** S-CSCF'de `max_expires` = `default_expires` = 3600, `min_expires` = 600. Yazılım UE'ye bu değerin %90'ını bildirir: 3240 s [DENEY]. Yenileme aralığı 3240 − 600 = 2640 s; 24 saatte 86 400 / 2640 = 32 yenileme.
- 600 s'den kısa süre isteyen UE'ye standarttaki 423 [24.229 §5.4.1.2.3] yerine en kısa süre verilir: 300 s isteyene 540 s bildirilir [DENEY].
- **Karar:** `max_nonce_reuse` = 20, telefonlarla çalıştığı bildirilen kurulumun değeri [DO5G]; yapılandırılır (6.3). S-CSCF, korumalı yenilemede AKA isteyip istememekte serbesttir [24.229 §5.4.1.2.2]. Telefon yenilemede son nonce'u yeniden gönderir [24.229 §5.1.1.4.2]:

| Yenileme | S-CSCF | SA ve `port_ps` |
|---|---|---|
| Aynı nonce, `nc` bir artmış, nonce'un ilk kullanımından beri 3600 s geçmemiş | 401 göndermeden 200 | Değişmez; P-CSCF takımın ömrünü uzatır (aşağıda). Security-Client'taki yeni değerler kullanılmaz |
| Aynı nonce, `nc` artmamış | Yeni 401, AKA | Yeni takım, aynı `port_ps` (aşağıda) |
| Nonce 3600 s'den eski veya 20 kez yeniden kullanılmış | Yeni 401, AKA | Yeni takım, aynı `port_ps` |

Üç satır da ölçüldü (3600 s yerine 20 s ile) [DENEY]; 20 kez sınırı kaynak koddandır, denenmedi [KAMAILIO]. 3600 s `auth_used_vector_timeout`'tur, ilk kullanımdan sayılır ve yeniden kullanımla uzamaz. Yenileme 2640 s'de bir olduğundan bir yenileme AKA'sız, sonraki AKA'lıdır: 24 saatte 32 yenilemenin 16'sı yeni SA kurar. 20 sınırı yalnızca daha sık yenileyen telefonda devreye girer. `max_nonce_reuse` = 0 her yenilemeyi AKA ile doğrular ve her seferinde yeni takım kurar.

- Korumasız REGISTER her zaman AKA ile doğrulanmalıdır [33.203 §7.4.0]. Nonce yeniden kullanımı açıkken bu kendiliğinden sağlanmaz: 5060'tan eski nonce ile gelen REGISTER 200 aldı [DENEY]. **Karar:** S-CSCF betiği `integrity-protected="no"` taşıyan her REGISTER'a, nonce'a bakmadan yeni sınama gönderir (`auts` taşıyan hariç). Aynı REGISTER bu kuralla 401 aldı [DENEY].

**AKA'lı yenilemede SA değişimi** [33.203 §7.4.0, §7.4.2a], [24.229 §5.1.1.4.2, §5.2.2.2], [DENEY]:

| # | Mesaj | SA | P-CSCF işlemi |
|---|---|---|---|
| 1 | UE→P-CSCF REGISTER | Eski | Yeni Security-Client (yeni `spi_uc`, `spi_us`, `port_uc`) saklanır, Security-Verify çıkarılır |
| 2 | P-CSCF→UE 401 | Eski | Yeni `spi_pc`, `spi_ps` ve `port_pc` ile yeni SA takımı kurulur, `port_ps` aynı kalır; UE yanıt vermezse takım 240 s sonra, aynı UE'ye yeni bir 401 gelirse hemen silinir |
| 3 | UE→P-CSCF REGISTER, `response` | Yeni | Bu sırada diğer mesajlar eski SA'dan akar |
| 4 | P-CSCF→UE 200 | Yeni | Yeni takım için ayrı kayıt oluşur; telefona giden istekler 5. satıra kadar eski SA'yı kullanır. Eski takımın bitmesine 64 × T1 = 128 s'den az kalmışsa 5. satır beklenmeden yeni takıma geçilir (`0020`) [24.229 Tablo 5.2.2-1]: çalarken biten takımdan 200 dönemez |
| 5 | UE'den yeni SA üzerinde ilk mesaj | Yeni | Giden istekler de yeni SA'ya geçer. UE eski SA'larını siler [33.203 §7.4.1a]. P-CSCF eski takımı 64 × T1 = 128 s sonra siler (130 s ölçüldü) [DENEY] |

- 2. satırdaki 401'i eski SA'ya `ipsec_receive` yöneltir: isteğin geldiği takımı bulur ve bütün yanıtların yolunu `port_pc` → `port_us` yapar (6.2, `0004` ve `0005`). `ipsec_forward` yanıtta çağrılmasa da 401 ve 200 ulaşır, yenileme tamamlanır; yamasız derlemede yanıt `port_ps`'ten `port_us`'a gidiyor, bu çiftin SA'sı olmadığı için telefona ulaşmıyordu. Telefona giden istekte çağrı zorunludur: onsuz istek SA bulamaz, çekirdek atar (6.3) [DENEY].
- AKA'lı yenilemede `port_ps` ve `port_us` değişmez, `port_pc` ve `port_uc` değişir [33.203 §7.4.0]; `port_ps`, telefonun bütün IMPU'ları silinene kadar sabittir [33.203 §7.1]. P-CSCF buna uyar (`0002`, `0006`): art arda üç yenilemede ve kayıt sürerken korumasız başlayan yeni kayıtta da `port_ps` aynı kaldı, aramada baştan kaydolan telefon aramayı bekletebildi ve kapatabildi [DENEY]. Tek ayrıklık, duran bir takımının portunu yeniden seçen telefondur: o takımı yitirmiş demektir, aynı `port_ps` iki takıma aynı politikayı verirdi; yeni `port_ps` alır. Standardın iki port çifti (`port_uc` ↔ `port_ps`, `port_us` ↔ `port_pc`) her takımda ayrı olduğundan eski ve yeni takımın XFRM politikaları çakışmadan yan yana durur. AKA'sız yenileme takımın ömrünü ilk kurulumdan 2640 + 3240 + 30 = 5910 s'ye uzatır, sonraki AKA'lı yenileme en erken 5280 s'dedir: iki takım en çok 630 s yan yana durur.
- **Bir takımın ömrü** [24.229 §5.2.2.2], [33.203 §7.4.2a] (`0019`): kayıt süresi + 30 s; yeni bir kayıt onu hiç kısaltmaz. Kaydın kendisi 30 s önce biter: bu sürede takım yalnızca REGISTER taşır, telefonun diğer mesajı yanıtsız atılır, telefona giden istek 480 alır.
- **Bir takımın sonu** [24.229 Tablo 5.2.2-1, §5.2.5.1], [33.203 §7.4.2a] (`0002`, `0014`): korumasız başlayan kaydın 200'ü UE'nin bütün eski takımlarını, yenilemenin 200'ü yenilemeyi başlatan dışındakileri hemen bitirir. Kayıt silme ve reddedilen sınama takımı 128 s, yanıtsız kalan sınama 240 s sonra bitirir, UE bir daha hiç görünmese de (denetim 5 s'de birdir). UE başına en çok üç takım olur: eski, yeni ve yanıt bekleyen; yenilemeden hemen sonra sınamalı silinip hemen baştan kaydolan telefonda, yeni kaydın 200'üne kadar dört. Sayı, telefonun ne sıklıkla kaydolduğuna bağlı değildir.
- **SPI ve port havuzu:** her takımın bir kaydı vardır; çifti, SA'ları ve politikaları çekirdekten silindikten sonra, kendi portlarıyla ve bir kez havuza döner. P-CSCF aynı UE'ye, duran bir takımının portlarını yeniden vermez; farklı UE'ler IP adresleriyle ayrılır. 8 çiftlik havuzla her bitiş yolu 16–40 kez denendi (kayıt silme, yenileme, yanıtsız ve reddedilen sınama, baştan kayıt, süre dolması, kaybolan telefon, RTR, iki telefon birden): hepsinde havuz tam geri geldi, çekirdekte takım kalmadı, hiçbir SPI eski SA'sı dururken yeniden kurulmadı. Modülün paylaşımlı belleği de tur sayısıyla artmadı [DENEY]. **Karar:** 64 port çifti ve `ipsec_spi_id_range` = 200 000, yani 100 000 SPI çifti. İlki bir UE'nin, ikincisi bütün UE'lerin aynı anda duran takımlarını sınırlar; kayıt sayısını sınırlayan bir havuz yoktur. En sık kullanımda bile ikisi de uzaktır: 32 telefon 10 s'de bir, her seferinde yeni adresle kaydolup sınamalı silinirse 128 s duran 2 takımla 32 × 12,8 × 2 = 820 takım durur; adresi değişmeyen telefonun yeni kaydı eskilerini bitirir.
- **Yeniden başlayan P-CSCF** (`0018`): telefon P-CSCF'nin yeniden başladığını bilmez ve eski takımlarını yeni kaydın sonuna kadar tutar [24.229 §5.1.1.5.1]; kendinde duran bir SPI'yi ya da `port_pc`'yi yeniden alırsa yeni takımı kuramaz. Havuz bu yüzden önceki çalışmanın çekirdekte kalan en yeni takımının arkasından, takım kalmadıysa (P-CSCF düzgün durdurulduysa) rastgele bir çiftten başlar. İki telefon ve üç CSCF'nin üç kez art arda `kill -9`'u ile ölçüldü: eski takımlarını tutan telefonların her biri ilk denemede kaydoldu [DENEY]. Düzgün durdurmadan sonra rastgele `port_pc`'nin telefonun duran takımındakine denk gelme olasılığı takım başına 1/64'tür; o kayıt başarısız olur, telefon yineler.
- UE her an korumasız REGISTER gönderebilir; SA'nın karşı uçta kalktığını düşündüğünde bu yolu kullanır [33.203 §7.4.0].
- UE'nin IP adresi değişirse UE SA'ları siler ve korumasız kayda başlar [33.203 §7.5].
- **Kayıt silme** (Expires 0): AKA ile doğrulanır, S-CSCF HSS'e SAR ile bildirir, 200 yeni SA'dan gider. Sınama gerektiyse silme için bir takım daha kurulur. Takımlar, sunucu işlemi bitince, 128 s (64 × T1) sonra silinir [24.229 §5.2.5.1]: 200 kaybolursa telefonun 2, 6, 14, 30, … s sonra yinelediği REGISTER yine yanıt alır; 30 s sonraki yineleme ölçüldü [DENEY].
- Yenileme arama sırasına denk gelirse yalnızca SIP'in SA'ları değişir; RTP IPsec'ten geçmediği için etkilenmez (1.3).

### 2.6 Oturum kaybı ve yeniden başlama

| Olay | Çekirdek tarafı | IMS tarafı | Kaynak |
|---|---|---|---|
| `ims` oturumu kapandı veya UE'nin 5G kaydı silindi | Süren aramaların Rx oturumlarına ASR; HSS işlevi S-CSCF'ye, abonenin **tüm IMPU'larını** Public-Identity olarak taşıyan RTR gönderir (yalnızca User-Name taşıyan RTR yanıtsız kalır) | P-CSCF aramayı kapatır, S-CSCF kaydı siler. P-CSCF'deki SA'lar kayıt süresi dolduktan 30 s sonra (en çok 3270 s) silinir. IP havuzu FIFO olduğu için (`core-network.md` 6.5) adres bu sürede başka bir UE'ye verilmez | [29.229 §6.1.9], [29.214 §4.4.6.3, §5.6.7], [DENEY] |
| CSCF süreçlerinden biri öldü veya bağı koptu | Tüm AF oturumları, 5QI 1 akışları ve HSS işlevindeki IMS kayıtları silinir, `ims` oturumları açık kalır | Süreç öldüyse üçü birlikte durur ve yeniden başlar (6.6); yalnızca bağ koptuysa aşağıdaki kural işler. Çekirdekteki (Linux) XFRM kayıtları süreçle silinmez; P-CSCF açılışta kendi kurduklarını siler | Karar; `core-network.md` 7.4, [DENEY] |
| Üç bağ yeniden kuruldu | SMF her açık `ims` oturumunda P-CSCF kurtarması yapar (aşağıda) | Kayıt yoktur | [23.380 §5.8.2] |
| Çekirdek yeniden başladı | PDU oturumları yoktur; UE yeniden kurar ve yeniden kaydolur | systemd üç süreci de yeniden başlatır (6.6); eski kayıt, arama ve SA kalmaz | Karar |

Kamailio'nun Diameter modülü `Origin-State-Id` göndermez ve gelen değeri kullanmaz. **Karar:** Dönem numarası yoktur; bağın kopması karşı uçtaki durumun kaybı sayılır.

**Süreç ölmeden kopan bağ.** Kamailio takılırsa (ör. CPU kalmaması) çekirdek 15 s sessizlikten sonra bağı kapatır; DPR de bağı kapatır (6.5). Süreç yaşadığı için kaydı, araması ve SA'ları durur, çekirdekte ise AF oturumları ve 5QI 1 akışları silinmiştir. Önlem alınmazsa arama iki telefonda ses akışı olmadan açık kalır. **Karar:**

1. `link_lost` olunca PCF sildiği her AF oturumu için `session_terminated` bildirir; `dia` bunları ASR'ye çevirir.
2. P-CSCF'nin bağı açıksa (kopan I- veya S-CSCF'nin bağıysa) ASR hemen gider. Kapalıysa `dia` Session-Id'leri saklar ve P-CSCF'nin yeni CER/CEA'sından hemen sonra gönderir. P-CSCF aramayı iki uca BYE ile kapatır ve STR gönderir; STR'ye 2001 dönülür.
3. Süreç gerçekten yeniden başladıysa Session-Id'yi tanımaz ve ASA göndermez [DENEY]; `dia` 10 s sonra bekleyen ASR'leri bırakır.
4. Üç bağ da dönünce P-CSCF kurtarması her telefonu yeniden kaydettirir (aşağıda). S-CSCF kaydı sürdüğünü sandığı için SAR'ı tür 2 ile gönderir; HSS işlevi bunu kayıt yokken de kabul eder [29.228 §6.1.2.1].

Ölçüm: süren aramada P-CSCF'nin 144 süreci 20 s durduruldu, bağ 16. saniyede kapatıldı; süreç devam edince hemen yeniden bağlandı, iki ASR'ye 2001 döndü ve iki uç da BYE aldı [DENEY].

**P-CSCF kurtarması.** Telefon, P-CSCF'nin kaydını kaybettiğini kendiliğinden bilmez; yeniden kaydı çekirdek tetikler:

| UE, PCO'da 0x0012 gönderdi mi | SMF | UE |
|---|---|---|
| Evet | Extended PCO'da P-CSCF adresini taşıyan PDU SESSION MODIFICATION COMMAND [23.380 §5.8.2.2], [24.501 §6.3.2.2] | Listeden bir adres alır ve ilk kayıt yapar; 0x0012 gönderen UE için adresin eskisinden farklı olması gerekmez. Süren oturumu varsa bitmesini bekleyebilir [24.229 §U.2.2.1C] |
| Hayır | 5GSM #39 "reactivation requested" ile PDU SESSION RELEASE COMMAND [23.380 §5.8.2.4] | Oturumu yeniden kurar, P-CSCF adresini yeniden alır, ilk kayıt yapar [24.501 §6.3.3.3] |

0x0012 göndermeyen UE'ye değişiklik mesajı yetmez: böyle bir UE yalnızca listede kullandığı P-CSCF yoksa yeni adres alır [24.229 §U.2.2.1C], gStack'te ise tek adres vardır.

---

## 3. Arama

### 3.1 QoS akışları

| 5QI | Tip | Öncelik | PDB | Radyoya kalan PDB | PER | Pencere | Kullanım |
|---|---|---|---|---|---|---|---|
| 5 | Non-GBR | 10 | 100 ms | 80 ms | 10^-6 | – | IMS sinyalleşmesi |
| 1 | GBR | 20 | 100 ms | 80 ms | 10^-2 | 2000 ms | Konuşma |
| 2 | GBR | 40 | 150 ms | 130 ms | 10^-3 | 2000 ms | Görüntülü konuşma; ilk sürümde reddedilir |

Kaynak: [23.501 Tablo 5.7.4-1]; radyo payı = PDB − 20 ms [23.501 Tablo 5.7.4-1 NOTE 13].

- Ses akışı, arama sırasında dinamik PCC ile ağ tarafından kurulur ve arama bitince silinir; eşzamanlı ses medyalarının tümü tek 5QI 1 akışını kullanır [NG.114 §4.5.2], [23.228 §Y.2.3.1].
- **Karar:** `ims` oturumunda QFI 5 = 5QI 5 (ARP 1), QFI 2 = 5QI 1 (ARP 2). ARP'de öncelik kazanma "tetikleyebilir", kaybetme "etkilenmez".

### 3.2 Arama akışı (UE-A → UE-B)

| # | Mesaj | İçerik ve ağ işlemi | Kaynak |
|---|---|---|---|
| 1 | INVITE, A→P→S→I→S→P→B | SDP teklifi: `m=audio`, codec'ler, `b=AS`, `b=RS`, `b=RR`; yerel kaynak ön koşulu "karşılanmadı"; Supported: `100rel`, `precondition` | [24.229 §5.1.3.1, §6.1.2] |
| 2 | P-CSCF | 100 Trying; Route listesi Service-Route ile karşılaştırılır; Record-Route, P-Asserted-Identity eklenir; codec ve medya türü politikası denetlenir (uymazsa 488) | [24.229 §5.2.6.3.3, §5.2.7.2, §6.2] |
| 3 | S-CSCF | A'nın IMPU'su yasaklı mı (6.5); iFC; aranan numara +MSISDN biçimine çevrilir (aşağıda); I-CSCF, LIR ile B'nin S-CSCF'sini öğrenir | [24.229 §5.4.3.2, §5.3.2.1], [29.229 Tablo 6.1.1] |
| 4 | 183, B→A | SDP yanıtı: tek codec, B'nin ön koşulu, A'nın sonucunun bildirilmesi istenir; Require: `100rel`, `precondition` | [24.229 §6.1.3, §5.1.4.1] |
| 5 | P-CSCF→PCF, önce B sonra A için | AAR; her UE için ayrı Rx oturumu. 183, iki AAA da geldikten sonra A'ya iletilir | [23.228 §5.6.2, §5.7.2], [29.214 §4.4.1], [DENEY] |
| 6 | PCF→SMF→UE/gNB | Bölüm 3.3: her iki UE'de 5QI 1 akışı | [23.502 §4.3.3.2] |
| 7 | PRACK / 200 | 183'ün onayı | [NG.114 §2.2.4], [RFC3262] |
| 8 | UPDATE / 200 | A'nın kaynağı hazır: ön koşul "karşılandı" | [24.229 §5.1.3.1], [NG.114 §2.2.5], [RFC3311] |
| 9 | 180, sonra 200 (INVITE), ACK | B kaynakları hazır olunca çalar; yanıtlanınca RTP iki yönde akar | [23.228 §5.7.2] |
| 10 | BYE / 200 | P-CSCF iki Rx oturumunu STR ile kapatır; 5QI 1 akışları silinir | [29.214 §5.6.5], [NG.114 §4.5.2], [DENEY] |

- SDP taşıyan her yanıtta P-CSCF, AAR'ı aynı oturumda yineler [23.228 §5.6.2], [DENEY]; değişmeyen bilgi yeni bir PDU oturumu değişikliği üretmez.
- Bir P-CSCF aramanın iki bacağını da taşır ve ikisinin Call-ID'si ile etiketleri aynıdır. **Karar:** diyalog içi istekte (re-INVITE, UPDATE) betik bacağı yönden seçer: UE'den gelen istek aramayla aynı yöndeyse (`is_direction("downstream")`) arayan, değilse aranan bacaktır; çekirdekten (I/S-CSCF) gelen istekte tersi geçerlidir. Yanlış seçimde bir UE'nin AF oturumu hiç güncellenmez [DENEY].
- Ağ ön koşul mekanizmasını kapatabilir ve UE'ler karşı tarafın ön koşul kullanmasına güvenmemelidir [NG.114 §2.2.5]. Mekanizma RFC 3312'dir ve RFC 4032 ile güncellenmiştir [24.229 §5.1.3.1], [RFC3312], [RFC4032]. **Karar:** Ağ ön koşula dokunmaz; ön koşulsuz INVITE'ta aynı QoS yordamı SDP yanıtı görülünce çalışır.
- Oturum zamanlayıcısını UE'ler kendi aralarında kurar; ağ `Session-Expires` ekleyebilir ama en az `Min-SE` (varsayılan 90 s) kadar [RFC4028 §8.1], [24.229 §5.1.3.1]. **Karar:** Ağ eklemez; akışın kaybını ASR bildirir.
- **Kaynak hatası.** Aşağıdaki üç yol ölçülmüştür [DENEY]:

| Durum | Çekirdek | Aramanın sonucu |
|---|---|---|
| PCF isteği baştan reddeder (oturum yok, medya türü yasak) | AAA, Experimental-Result (6.5) | A'ya 488; B'ye, 183'ü yinelediğinde CANCEL |
| gNB akışı reddeder veya kaynak, arama yanıtlanmadan kaybolur | AAA başarılıdır, ardından ASR | A'ya 488, B'ye CANCEL (`Reason: SIP;cause=488`) |
| Kurulmuş aramada akış silindi (3.5), `ims` oturumu kapandı veya bağ koptu (2.6) | ASR | İki yöne BYE, iki STR |
| Süren aramada akışın **değiştirilmesi** başarısız (gNB veya UE reddi) | Eski kural değişmeden etkin kalır [29.512 §4.2.4.15]; ASR gönderilmez | Arama eski hız ve süzgeçle sürer |

NG.114 bu durumda SIP oturumunun ağ tarafından bitirilmesini ister [NG.114 §4.6]. Standart yanıtlar 500 ve `Reason: 503` taşıyan BYE'dır [24.229 §5.2.7.2, §5.2.8.1.2]; yazılımın yanıt kodu 488'dir.

**Aranan numara.** Telefon numarayı çevrildiği gibi gönderir: `sip:<numara>;phone-context=<bağlam>@<alan adı>;user=phone` veya `tel:<numara>;phone-context=<bağlam>`. Bağlam, ev ağına göre yerel numarada ev ağı alan adı, bulunulan yere göre yerel numarada erişim ağı bilgisini taşıyan bir alt addır (ör. `001.01.5gs.<alan adı>`) [24.229 §5.1.2A.1.5, §7.2A.10.3], [NG.114 §2.2.3.2], [RFC3966 §5.1.5]. HSS'teki IMPU ise `+<MSISDN>`'dir (2.1); çevrim yapılmazsa numara bulunmaz. Yerel numaranın çevrimi operatör politikasıdır [24.229 §5.7.1.7.1].

**Karar:** Çevrimi S-CSCF betiği, iFC'den ve LIR'den önce yapar. Ülke kodu, ulusal önek ve uluslararası önek yapılandırmadadır (6.3). `-`, `.`, `(`, `)` silinir, `phone-context` atılır:

| Numara | Sonuç | Örnek (ülke kodu 44, önekler 0 ve 00) |
|---|---|---|
| `+` ile başlar | Aynen | `+447700900123` → `+447700900123` |
| Uluslararası önekle başlar | Önek → `+` | `00447700900123` → `+447700900123` |
| Ulusal önekle başlar | Önek → `+<ülke kodu>` | `07700-900.123` → `+447700900123` |
| Diğer | Başına `+<ülke kodu>` | `7700900123` → `+447700900123` |

Sonuç `sip:+<numara>@<alan adı>;user=phone` biçimindedir. I-CSCF, HSS'in tanımadığı numaraya 604, tanınan ama IMS'e kayıtlı olmayan aboneye 480 döner; ikisi de standarda uygundur [24.229 §5.3.2.1], [KAMAILIO]. Tablodaki satırlar sabitlenen sürümde denendi. I-CSCF, `user=phone` taşıyan adres için LIR'de `tel:+<numara>` gönderir [DENEY]; HSS işlevi her iki IMPU biçimini de bulur.

### 3.3 QoS akışının kurulması

1. **PCF:** AAR'dan medya bileşenini PCC kuralına çevirir [29.513 Tablo 7.2.3-1, Tablo 7.2.3-2, Tablo 7.3.3-1]. Kamailio'nun `Max-Requested-Bandwidth-UL/DL` alanları iki UE için de aynıdır (UL = teklifin `b=AS`'ı, DL = yanıtınki), yani arayan UE'de yönler terstir; `Flow-Status` her zaman "açık"tır [DENEY]. **Karar:** Bant genişliği, yön, `rtcp-mux` ve `a=rtcp`, AAR'daki `Codec-Data` içindeki SDP'den; IP adresi ve portlar `Flow-Description`'dan alınır.

   **SDP'nin sahibi.** `Codec-Data`'nın ilk satırı `uplink` ise SDP UE'den gelmiş, `downlink` ise UE'ye gönderilmiş olmalıdır [29.214 §5.3.7]. Kamailio bu satırı arama yönüne göre sabit yazar: aranan taraf re-INVITE gönderdiğinde iki oturumda da etiket ters gelir, `Flow-Description` ise doğru kalır [DENEY]. **Karar:** Etikete bakılmaz; `m=` portu `Flow-Description`'daki UE portuna eşit olan SDP UE'nindir. İki tarafın portu aynıysa sahip belirlenemez: iki yönde de iki `b=`'nin büyüğü kullanılır, tek yönlü kapı iki yöne açılır.

   | Alan | Kural |
   |---|---|
   | 5QI | `audio` → 1; `video` → 2 (Tablo 7.3.3-1'deki örnek eşleme; ilk sürümde reddedilir) |
   | UL medya hızı | UE'ye **gönderilen** SDP'deki `b=` |
   | DL medya hızı | UE'den **gelen** SDP'deki `b=` |
   | `b=TIAS` ve `a=maxprate` birlikte | TIAS + 320 bit × maxprate; 320 bit = IPv4 (20) + UDP (8) + RTP (12) bayt başlık [RFC3890 §6.4]. `b=AS` de varsa TIAS geçerlidir |
   | Yalnızca `b=AS`, veya TIAS `a=maxprate`'siz | `b=AS` × 1000 bit/s |
   | İkisi de yok | 42 kbit/s (karar; EVS 24,4'ün `b=AS` değeri) |
   | RTCP, `a=rtcp-mux` yok | Ayrı RTCP akışı. `RS` ve `RR` varsa toplamı; biri varsa medya hızının %5'i ile onun büyüğü; ikisi de yoksa medya hızının %5'i |
   | RTCP, `a=rtcp-mux` var | Tek akış: medya hızı + RS + RR; yoksa medya hızı × 1,05 [RFC5761] |
   | GBR | = MBR (operatör politikası yoksa) |
   | Kapı | Yön, SDP **yanıtından** alınır; teklifte `inactive` varsa o geçerlidir [29.513 Tablo 7.2.3-2 NOTE 4]. Aşağıdaki tablo. Port 0 ise bileşen kaldırılır; `rtcp-mux` anlaşılmışsa yön ne olursa olsun açık. RTCP her durumda iki yönde açıktır [29.514 §4.2.2.3, §4.2.3.3] |
   | RTCP portu | `a=rtcp` varsa o port, yoksa RTP portu + 1 [RFC3605] |
   | Oturum bağlama | `Framed-IP-Address` → tek PDU oturumu |

   RTP kapısı, yanıttaki yöne göre [29.513 Tablo 7.2.3-1]:

   | Yanıttaki yön | Yanıt UE'den geldi | Yanıt UE'ye gönderildi |
   |---|---|---|
   | `sendrecv` veya yok | UL ve DL | UL ve DL |
   | `sendonly` | Yalnızca UL | Yalnızca DL |
   | `recvonly` | Yalnızca DL | Yalnızca UL |
   | `inactive` | Kapalı | Kapalı |

   `Codec-Data` yalnızca `m=` satırıyla başlayan medya bölümünü taşır; oturum düzeyinde yazılmış yön ve `b=` satırları görünmez [DENEY]. **Karar:** Görünmeyen yön `sendrecv` sayılır, yani kapı açık kalır ve ses kesilmez. `b=RS` ve `b=RR`'nin yeri zaten medya düzeyidir [26.114 §7.3.1]; medya düzeyinde `b=AS` yoksa tablodaki 42 kbit/s geçerlidir.

   Süzgeçler:

   | Yön | Kaynak IP | Hedef IP ve port | Kaynak port |
   |---|---|---|---|
   | UL | UE | UE'ye gönderilen SDP'deki `c=` ve `m=` | Kullanılmaz |
   | DL | UE'ye gönderilen SDP'deki `c=` | UE'den gelen SDP'deki `c=` ve `m=` | Kullanılmaz |

   Kamailio `Flow-Description`'da kaynak portu da verir; PCF onu süzgece koymaz, çünkü SDP yalnızca alış portunu bildirir.

   **Örnek (test girdisi, bölüm 9).** Arayan A `10.46.0.10`, aranan B `10.46.0.11`. A'nın AF oturumunun ölçülen içeriği [DENEY]: Framed-IP-Address `10.46.0.10`; Media-Component-Number 1, Media-Type 0; **tek** Media-Sub-Component (Flow-Number 1) içinde dört Flow-Description, RTP ve RTCP birlikte:

   ```
   permit out 17 from 10.46.0.11 50000 to 10.46.0.10 49152
   permit in 17 from 10.46.0.10 49152 to 10.46.0.11 50000
   permit out 17 from 10.46.0.11 50001 to 10.46.0.10 49153
   permit in 17 from 10.46.0.10 49153 to 10.46.0.11 50001
   ```

   İki Codec-Data; ilk iki satır LF, SDP satırları CRLF ile biter, sonda bir sıfır bayt vardır:

   ```
   uplink                            downlink
   offer                             answer
   m=audio 49152 RTP/AVP 96          m=audio 50000 RTP/AVP 96
   b=AS:42                           b=AS:41
   b=RS:600                          b=RS:600
   b=RR:2000                         b=RR:2000
   a=rtpmap:96 EVS/16000/1           a=rtpmap:96 EVS/16000/1
   ```

   B'nin oturumunda Framed-IP-Address `10.46.0.11`'dir, Flow-Description uçları yer değiştirir, etiketler `downlink`/`offer` ve `uplink`/`answer` olur. Beklenen sonuç ve türevleri:

   | Durum | Codec-Data'daki fark | A: UL, DL | B: UL, DL |
   |---|---|---|---|
   | Arama | – | RTP 41 000, 42 000 bit/s; RTCP 2600, 2600 | RTP 42 000, 41 000; RTCP 2600, 2600 |
   | A bekletir (re-INVITE A'dan) | Teklif `a=sendonly`, yanıt `a=recvonly` | Açık, kapalı | Kapalı, açık |
   | B bekletir (re-INVITE B'den) | Teklif B'nin SDP'si (port 50000) ve `a=sendonly`, yanıt A'nın SDP'si ve `a=recvonly`; etiketler arama sırasındaki gibi kalır, yani terstir | Kapalı, açık | Açık, kapalı |
   | Yön oturum düzeyinde yazılmış | Yön satırı yok | Açık, açık | Açık, açık |
   | `inactive` | Teklifte veya yanıtta `a=inactive` | Kapalı, kapalı | Kapalı, kapalı |
2. **SMF:** kuralı 5QI + ARP ile eşleşen akışa bağlar, yoksa yeni akış açar; akıştaki son kural silinince akış silinir [29.513 §6.4].
3. **UPF, UL:** yeni akışın UL PDR'si ve QER'i (QFI 2, SDF MBR) N1N2 iletiminden **önce** yazılır; UE akışı kullanmaya başladığında kural hazırdır [23.502 §4.3.3.2 adım 2a]. DL kuralı bu adımda yazılmaz.
4. **AMF→gNB:** PDU SESSION RESOURCE MODIFY REQUEST; GBR QoS Flow Information (GFBR/MFBR DL/UL) ve NAS PDU SESSION MODIFICATION COMMAND [38.413 §8.2.3, §9.3.1.10], [23.502 §4.3.3.2]. UE CM-IDLE ise önce paging [23.502 §4.2.3.3].
5. **UPF, DL:** gNB akışı kabul edince DL PDR'si ve QER'i yazılır [23.502 §4.3.3.2 adım 8a]. gNB yeni akışı reddederse UL kuralı da silinir ve ASR gider; süren akışın değişikliğini reddederse eski kural kalır (3.2). SDF MBR'yi UPF iki yönde, akışın MFBR'sini yalnızca DL'de uygular; UL MFBR gNB'dedir [23.501 §5.7.1.8].
6. **UE:** yeni QoS kuralı (paket süzgeçleri) ve akış tanımı (5QI, GFBR, MFBR dört değeri zorunlu) [24.501 §9.11.4.12, §9.11.4.13]; COMPLETE. T3591 = 16 s.

Adım 5'ten önce gelen DL RTP varsayılan akışın kapısında atılır (1.3). Arama bu arada yanıtlanmamıştır: B, kaynağı hazır olmadan çalmaz.

Medya + RTCP toplamı, yani akışın GFBR ve MFBR'si, IPv4:

| Codec | `b=AS` (kbit/s) | RS ve RR yok: × 1050 | RS + RR = 14 000 bit/s (üst sınır) |
|---|---|---|---|
| EVS 13,2 | 30 | 31,5 kbit/s | 44 kbit/s |
| EVS 24,4 | 42 | 44,1 kbit/s | 56 kbit/s |
| AMR-WB 12,65 | 30 | 31,5 kbit/s | 44 kbit/s |
| AMR-WB 23,85 | 41 | 43,05 kbit/s | 55 kbit/s |

UE, SDP'ye RS ve RR'yi koymak zorundadır; RS en çok 8000, RR en çok 6000 bit/s'dir [26.114 §7.3.1], [NG.114 §3.6.3], [RFC3556]. Gerçek aramada bu yüzden `b=AS` × 1000 + RS + RR geçerlidir; %5 kuralı yalnızca eksik SDP içindir. `b=AS` değerleri [26.114 Tablo 6.8, 6.9] (AMR-WB bant verimli, EVS header-full biçim). Ses paketi aralığı 20 ms'dir; `ran-protocols.md` 2.4.1'deki UL izin aralığı bu değeri kullanır.

### 3.4 Codec ve medya

- UE, SDP teklifinde EVS, AMR-WB ve AMR sunar; EVS öncelikli listelenir [26.114 §5.2.1, §6.2.2.2], [NG.114 §3.2.1].
- Codec seçimi iki telefon arasındadır. NG.114 codec desteğini yalnızca kullanıcı düzlemini sonlandıran IMS elemanlarından ister [NG.114 §3.2.1]. **Sonuç: gStack medyayı çözmez, EVS/AMR kütüphanesi gerekmez.** Çözme yalnızca anons, konferans veya PSTN gibi medya sonlandıran işlevlerde gerekir; bunlar kapsam dışıdır.
- **Karar:** P-CSCF politikası `audio` + EVS/AMR-WB/AMR/`telephone-event` kabul eder, SDP'yi değiştirmez; `video` satırının portu yanıtta 0 yapılmaz, istek 488 ile reddedilir ve gövdede izin verilenler listelenir [24.229 §6.2].

### 3.5 Boştaki UE'ye gelen arama ve radyo kaybı

- UE hücrede boşta (CM-IDLE) iken gelen INVITE, P-CSCF→UPF yolundan DL veri olarak gelir: UPF tamponlar → `DownlinkDataReport` → SMF → AMF → paging → servis isteği [23.502 §4.2.3.3].
- **Karar:** `ims` oturumunun UPF tamponu en çok 64 pakettir ve süre sınırı yerine paging yordamının sonuna kadar tutulur (varsayılan oturumda 512 paket / 5 s).
- Arama sırasında N2 bağlantısı bırakılırsa ses akışının durumu nedene bağlıdır [23.502 §4.2.6 adım 6a]; ayrıntı `core-network.md` 7.4'tedir:

| Neden | Akış | IMS'e bildirim |
|---|---|---|
| Kullanıcı eylemsizliği (`user-inactivity`), yönlendirme (`redirection`), UE'nin yeni bir bağlantıdan SERVICE REQUEST veya REGISTRATION REQUEST göndermesi | SMF korur; DL ses tamponlanır, UE'nin yeni bağlantısında akış yeniden kurulur | Yok; arama sürer |
| Diğer her neden, ör. `radio-connection-with-ue-lost`, SCTP kopması | SMF siler [23.502 §4.3.3] | PCF, aramanın Rx oturumuna ASR gönderir; arama 3.2'deki gibi biter [23.228 §Y.2.4], [29.214 §5.6.7] |

### 3.6 SMS

Ağın SMS over IP veya SMS over NAS'tan en az birini desteklemesi istenir [NG.114 §2.4]; sesli arama yordamlarının hiçbiri SMS'e bağlı değildir. **Karar:** İlk sürümde SMS yoktur; REGISTER yanıtında ve NAS'ta SMS desteği bildirilmez. İleride SMS over IP için S-CSCF, `+g.3gpp.smsip` taşıyan kayıtlarda SIP MESSAGE'ı IP-SM-GW işlevine yönlendirir [24.341 §5.3], [23.204 §6].

---

## 4. VoNR ve EPS fallback

| | VoNR | EPS fallback |
|---|---|---|
| Ses nerede taşınır | NR'da 5QI 1 akışı | LTE'de EPS taşıyıcısı |
| Tetik | gNB, ses akışı isteğini kabul eder | gNB isteği `IMS voice EPS fallback or RAT fallback triggered` nedeniyle reddeder, UE'yi E-UTRAN'a yönlendirir |
| Gereken ağ | gNB + 5GC + IMS | Ayrıca eNB, MME, SGW, PGW-C+SMF |
| Kaynak | [23.501 §5.16.3.2] | [23.502 §4.13.6.1], [38.413 §9.3.1.2] |

gStack'te yalnızca NR hücresi ve 5GC vardır; EPS fallback mümkün değildir. **Tek yol VoNR'dır.** Bunun sonucu: VoNR'ı desteklemeyen veya kapalı tutan bir telefon bu hücrede sesli arama yapamaz; böyle bir "voice centric" UE hücreyi bırakır [23.501 §5.16.3.5].

---

## 5. Gerçek telefon davranışı

### 5.1 Ağın sağlaması gereken koşullar

1. Yayınlanan PLMN = SIM PLMN'i. Farklıysa telefon dolaşımda sayılır ve VoLTE/IMS'i kapatır [DO5G-T §3]. `core-network.md` 4.1'deki "SIM 001/01, hücre 901/70" yedeği bu yüzden ses için kullanılamaz.
2. PLMN özel ağ aralığında olmamalı: 999-70, 315-010 gibi PLMN'lerde telefonlar IMS'i kapatır; 001-01 önerilir [DO5G-T §3]. Bu yüzden iki telefon türünün ortak PLMN'i olan 999/99 yalnızca veri içindir.
3. `ims` DNN aboneliği ve `ims` APN'i; kullanıcı `ims`'i etkin veri APN'i olarak seçmemelidir [DO5G-T §3].
4. IMS VoPS = 1, IMS kaydı kısa sürede başarılı. srsRAN belgesi, IMS kaydı olmayan Pixel 6'nın 180 s sonra 5G'den ayrıldığını bildirir [SRSRAN-COTS].

### 5.2 Android

VoNR'ı operatör yapılandırması belirler [ANDROID-CC]. Varsayılanlar Android 14, 15 ve 16 kaynağında aynıdır [ANDROID-AOSP]:

| Anahtar | Anlamı | Varsayılan |
|---|---|---|
| `carrier_volte_available_bool` | false ise VoLTE/IMS kesin kapalı | **Kapalı** |
| `vonr_enabled_bool` | false ise VoNR kesin kapalı (API 34) | **Kapalı** |
| `vonr_on_by_default_bool` | VoNR kullanıcı ayarının ilk değeri | Açık |
| `vonr_setting_visibility_bool` | VoNR menüsünün görünmesi | Açık |

Bilinmeyen PLMN'de ilk iki anahtar kapalı kaldığı için telefon VoNR'ı denemez. İkisini root'suz açmanın kaynaklı yolu:

1. SIM'deki ARA-M (AID `A00000015141434C00`), uygulamanın sertifika özetini (SHA-1 veya SHA-256), isteğe bağlı paket adını ve izin alanını taşır; bu uygulama operatör ayrıcalığı alır [ANDROID-UICC], [ANDROID-CARRIER].
2. Ayrıcalıklı uygulama `CarrierService#onLoadConfig`'i gerçekler ve `carrier_volte_available_bool` ile `vonr_enabled_bool`'u `true` döndürür; değerler varsayılan yapılandırmanın üzerine yazılır [ANDROID-AOSP].
3. Telefon yazılımı yapılandırma değişince `vonr_enabled_bool`'u okuyup modeme VoNR'ı açma komutu verir (`GsmCdmaPhone.updateVoNrSettings` → `setVoNrEnabled`) [ANDROID-AOSP].

Üretici modemi bu komuta ayrıca kendi operatör dosyasıyla sınır koyabilir (aşağıdaki tablo). CoIMS projesi 1. adımı kullanan hazır uygulamadır: ARA-M'ye `pySim` ile CoIMS'in imza özeti yazılır. Belgesi yalnızca VoLTE ve VoWiFi'yi açtığını söyler; VoNR'dan söz etmez [COIMS]. sysmoISIM-SJA5'te ARA-M uygulaması hazır gelir [COIMS].

**Telefonların sunduğu IPsec algoritmaları.** Android'de IPsec varsayılan açıktır (`ims.sip_over_ipsec_enabled_bool`); listelerin varsayılanı Android 14, 15 ve 16'da aynıdır: bütünlük `hmac-md5-96`, `hmac-sha-1-96`; şifreleme `null`, `des-ede3-cbc`, `aes-cbc` (`ims.ipsec_authentication_algorithms_int_array`, `ims.ipsec_encryption_algorithms_int_array`). Anahtarların tanımladığı değerler arasında GCM ve GMAC yoktur [ANDROID-AOSP]. Yakalanmış REGISTER'larda sunulan birleşimler, listedeki sırayla:

| Telefon | md5 | sha-1 | Hangi grup önce | `prot`, `mod` | Kaynak |
|---|---|---|---|---|---|
| Samsung SM-G9300 | des, aes, null | des, aes, null | md5 | Var | [O5GS-I] #564; [DO5G-I] #458'deki Samsung kaydı kesiktir, görünen ilk üç teklif aynıdır |
| Huawei Nova 7 | des, aes, null | des, aes, null | sha-1 | Var | [O5GS-I] #564 |
| Xiaomi Mi 9 Pro 5G | des, aes, null | des, aes, null | md5 | Yok | [O5GS-I] #337 |
| Nokia 3.2 | des, aes, null | des, aes, null | md5 | Yok | [O5GS-I] #3457 |
| Nokia TA-1272 veya Android 11'li ikinci telefon (hangisi olduğu yazılmamış) | null, des, aes | null, des, aes | md5 | Yok | [DO5G-I] #35 |
| Sony Xperia XZ1 | null | null | md5 | Yok | [DO5G-I] #43 |

Hepsinde `hmac-sha-1-96` / `null` vardır, hiçbirinde GCM veya GMAC yoktur; 6.1 bu telefonlar için yeterlidir. Pixel ve OnePlus için yakalanmış teklif bulunamadı; bir katılımcı OnePlus 5 ve Pixel 3a'nın IPsec kullanmadığını yazar, kayıt eklemez [O5GS-I] #337.

| Telefon ailesi | Projenin gözlemi [DO5G-T §3] |
|---|---|
| Pixel | CoIMS bir kez çalıştırılır |
| Qualcomm tabanlı | Üretici MBN dosyası IMS'e izin vermelidir; CoIMS yalnızca Android düzeyini açar |
| MediaTek tabanlı | Ayrıca gizli IMS menüsünde `voice_support` açılır |
| Samsung, Android ≥ 10 | Root olmadan mümkün değil |

### 5.3 iPhone

- iOS 17 ve sonrasında özel ağlar yalnızca veri içindir; MCC 999'un tamamı ve listelenen ulusal PLMN'ler özel ağdır; 001/01 listede yoktur [APPLE]. Apple'ın desteklediği PLMN'lerin hiçbirinde ses yoktur.
- Tek karşı kanıt proje belgesidir: 001-01'de VoLTE çalışır, VoLTE iPhone'da varsayılan açıktır, `ims` APN girişi eklenmez, iPhone 13 Pro ile Xiaomi 11T arasında VoNR araması yapılmıştır; iPhone 001-01'i reddederse SIM önce 999-70 ile bağlanıp sonra 001-01'e yeniden programlanır [DO5G-T §3, §10, §12].

### 5.4 SIM

`core-network.md` 4.2'deki dosyalara ek:

| Dosya | Değer | Kaynak |
|---|---|---|
| ISIM EF_IMPI, EF_DOMAIN, EF_IMPU | Bölüm 2.1 biçiminde; IMPU ilk kaydı varsayılan IMPU'ya bağlı | [31.103 §4.2.2–4.2.4] |
| ISIM anahtarı, OPc | Abone kaydındaki `isim` anahtarı | [33.203 §8.1] |
| EF_P-CSCF | Boş; adres PCO ile verilir | [31.103 §4.2.8] |
| ARA-M | Yukarıdaki ayrıcalıklı uygulamanın imza özeti (5.2) | [ANDROID-UICC], [COIMS] |

---

## 6. IMS sunucusu

### 6.1 Karar ve gerekçe

**Karar (I1, kapandı):** CSCF'ler hazır açık kaynak yazılımla, Kamailio ile çalışır. CSCF'yi C++ ile yazma yolu uygulama planından çıkmıştır: kullanıcı hazır yazılımı seçti; aynı işi yapan `ims_*` modülleri ile `lib/ims` 2,77 MB C kaynağıdır (6.1.6; ölçüm: `find src/modules/ims_* src/lib/ims -name '*.[ch]'` boyut toplamı).

gStack'in 5G tarafı kendi kodumuzdur: PCF modülü, SMF'de dinamik QoS akışı, IMS DNN'i, IMS VoPS, UDM içinde HSS işlevi, UPF içi anahtarlama ve Diameter bağı. Kamailio (GPL, depo kökündeki `COPYING`) ayrı süreçtir; kodu depoya alınmaz ve gStack'e bağlanmaz. Tek istisna 6.2'deki yama dosyasıdır; Kamailio'nun kendi lisans başlığını (GPL-2.0-or-later) taşır.

| Aday | Sonuç | Sebep |
|---|---|---|
| Kamailio 6.1 dalı, sabit commit [KAMAILIO] | **Seçildi** | IPsec, AKA, üç CSCF ve Rx/Cx modülleri hazır; yayımlanmış dal; kayıt, yenileme ve arama akışı bu makinede ölçüldü (6.7) |
| Kamailio `master` | Hayır | Geliştirme dalı. `aes-gcm`/`aes-gmac` (`c34c075200`, 2026-11-09), SPI'ların UE'ninkinden ayrı tutulması (`2e5ff09367`) ve N5 yalnızca buradadır; bilinen telefon teklifleri bunları gerektirmez (5.2). `AKAv2-SHA-256` ve algoritma seçimi düzeltmesi burada da yoktur |
| Kamailio 5.5.4 (Ubuntu 22.04 deposu) | Hayır | SHA-1 için standart dışı `hmac-sha1-96` adını bekler; telefonun gönderdiği `hmac-sha-1-96`'yı tanımaz |
| Kamailio 6.1.6 paketi (`deb.kamailio.org`, jammy) | Hayır | 6.2'deki dört düzeltmeyi içermez; depo yalnızca son sürümü tuttuğu için sabitlenemez |
| OpenSIPS 4.0 | Hayır | CSCF modülü yoktur, davranış betikle yazılır; VoNR'ı telefonla deneyen proje 5G yolunu "broken" diye niteler [DO5G-T §12], [OPENSIPS] |

Telefonla denenmiş en yakın örnek docker_open5gs'tir: Kamailio `master` 9874599e (2026-06-02) ile iPhone 13 Pro ve Xiaomi 11T arasında VoNR araması yapılmıştır [DO5G-T §12], [DO5G]. O sürüm ile seçilen sürüm aynı özet ve ESP algoritmalarını destekler; fark, örneğin PCF'ye Rx ile değil N5 betiğiyle bağlanmasıdır.

### 6.2 Sürüm, modüller, derleme

**Karar:** Dal `6.1`, commit `45d57b250b00c33aa430fafda6908da32beabe41` (2026-12-23). 6.1.6 etiketinden (2026-11-25) sonraki şu düzeltmeler gereklidir:

| Commit | Düzeltme |
|---|---|
| `45d57b250b` | Rx oturumuna uygulama üretici kimliği yazılır; yoksa ASR'den veya zaman aşımından sonra STR gönderilmez, PCF'deki oturum açık kalır |
| `1517714ef4` | Security-Server başlığında uzunluk sınırı |
| `dd262cc273` | CK ve IK uzunluk denetimi |
| `f215927f7c` | XFRM netlink öznitelik uzunluğu |

Bu dördünü içeren ilk 6.1.x sürümü çıkınca, 10.1'deki IMS testleri yeni sürümle geçerse o etikete geçilir. Sabitlenen değer betikteki tek satırdır; sürüm sessizce yükselmez.

**Yamalar.** `scripts/ims/patches/` altındaki yirmi iki yama, Kamailio'nun lisans başlığıyla, bu commit'e uygulanır. Her dosyanın başında gerekçesi ve standart maddesi yazar.

| Yama | Modül | Düzelttiği | Standart |
|---|---|---|---|
| `0001` | `ims_ipsec_pcscf` | Algoritma seçimi, aşağıda | [33.203 §7.2, Ek H] |
| `0002` | `ims_ipsec_pcscf`, `ims_registrar_pcscf` | Her SA takımının tek kaydı olur, çifti bir kez ve kendi portlarıyla geri döner. Yanıtsız kalan veya reddedilen sınamanın ve sınamalı kayıt silmenin takımı, telefon geri gelmezse sonsuza dek kalıyordu; yenileme çifti iki kez ve yanlış portla bırakıyordu; bir UE'nin 401'i öteki UE'lerin kullanılmamış takımlarını da siliyordu; duran takımın portları aynı telefona yeniden verilebiliyordu; AKA'lı yenilemede `port_ps` değişiyordu | [24.229 §5.2.2.2], [33.203 §7.1, §7.4.0] |
| `0003` | `ims_ipsec_pcscf` | Telefona giden isteğin Via'sında ve Record-Route'unda `port_pc` yerine `port_ps` | [24.229 §5.2.6.4.3] |
| `0004` | `ims_ipsec_pcscf`, `ims_registrar_pcscf`, `ims_usrloc_pcscf` | `ipsec_receive`: korumalı porta gelen mesajın takımı P-CSCF'nin kendi kaydında aranır; göndericinin başlıklarından tanınıyordu. Sınamanın yanıtı anlaşmayı yinelemelidir. İstekler, telefon yeni takımı kullanana kadar eski takımdan gider; yenilemenin reddi eski takımdan döner | [33.203 §7.1, §7.4.2a], [24.229 §5.2.2.2] |
| `0005` | `ims_ipsec_pcscf` | P-CSCF'nin kendi yanıtları (100, CANCEL'ın 200'ü, hatalar) SA üzerinden gider | [33.203 §7.1] |
| `0006` | `ims_ipsec_pcscf` | Kayıt sürerken korumasız başlayan yeni kayıtta da `port_ps` değişmez; aramada baştan kaydolan telefon aramayı kapatamıyordu | [33.203 §7.1 NOT 7] |
| `0007` | `ims_dialog` | P-CSCF'nin BYE'ı eski bir CSeq'le gidiyor, aranan telefon 500 ile reddedip aramada kalıyordu | [24.229 §5.2.8.1.2] |
| `0008` | `ims_dialog` | Yeni aramanın yanıtı, sürecin bir önceki aramasına bağlanabiliyordu; yeni aramanın Rx oturumuna STR gitmiyordu | [29.214 §4.4.4] |
| `0009` | `ims_registrar_pcscf` | Yitirilmiş bir kaydın istemci veya sunucu portunu yeniden kullanan telefon, eski kayıt bitene kadar kaydolamıyordu: 200 eski kaydın takımından gidiyordu | [33.203 §7.1] |
| `0010` | `ims_dialog` | İlk telefon BYE'ı hemen yanıtlarsa ikincisine BYE gönderilmiyordu | [24.229 §5.2.8.1.2] |
| `0011` | `ims_dialog` | PRACK veya UPDATE'ten sonra, yanıtlanmamış arama P-CSCF tarafından bitirilemiyordu | [24.229 §5.2.8.1.1] |
| `0012` | `ims_ipsec_pcscf` | Takım, sınanan IMPI'nindir; onun SA'sından gelen başka bir IMPI'nin REGISTER'ı 403 alır, eskiden S-CSCF'ye gidiyordu | [24.229 §5.2.2.2], [33.203 §7.1] |
| `0013` | `ims_ipsec_pcscf` | Başlangıçta önceki çalışmanın bütün SA ve politikaları silinir; 8192 baytlık tampona on iki takımın politikaları, 34 takımın SA'ları sığıyordu; kalan SA, SPI'sini alan yeni kaydı engeller | [33.203 §7.1] |
| `0014` | `ims_ipsec_pcscf` | Eski takımlar standardın tablosuna göre biter (`ipsec_settle`); her biri onu kuran kaydın süresi dolana kadar duruyordu | [24.229 Tablo 5.2.2-1, §5.2.5.1], [33.203 §7.4.2a] |
| `0015` | `ims_ipsec_pcscf` | Her 401'de çözülen Security-Client'ı tutan bellek bloğu geri verilmiyordu | [33.203 §7.2] |
| `0016` | `ims_auth` | S-CSCF vektörü 401'i gönderdikten sonra saklıyordu; yanıt daha önce gelirse doğru yanıtı yeniden sınıyor, telefon kaydolamayıp zamanlayıcısını bekliyordu | [24.229 §5.4.1.2.2] |
| `0017` | `ims_registrar_pcscf` | Korumasız portun geçici kaydı, telefon yeni bir REGISTER göndermiş olsa da ilk süresinde bitiyordu; 401 o arada gelirse Security-Server'sız gidiyor, telefon onu reddediyordu | [24.229 §5.2.2.2] |
| `0018` | `ims_ipsec_pcscf` | Havuz her açılışta aynı çiftle başlıyordu; P-CSCF yeniden başlayınca eski takımlarını tutan telefon aynı SPI'leri alıyor, kaydolamıyordu | [33.203 §7.1] |
| `0019` | `ims_ipsec_pcscf` | SA ömrü kayıt süresi + 30 s; kayıtla aynı anda bitiyordu | [24.229 §5.2.2.2] |
| `0020` | `ims_ipsec_pcscf` | Eski takımın bitmesine 64 × T1 kala yenisine geçilir; çalarken eski takımı biten aramanın 200'ü kayboluyordu | [24.229 Tablo 5.2.2-1] |
| `0021` | `ims_ipsec_pcscf` | Takımı biten telefona yinelenen mesaj korumalı porttan ESP'siz çıkıyordu; artık gönderilmez | [33.203 §7.1] |
| `0022` | çekirdek (`core/parser`) | Adı bozuk bir başlıkta mesajın kalanı, nonce ve `response` dahil, günlüğe yazılıyordu | 6.6 |

- `build_kamailio.sh`, commit denetiminden sonra her yamayı `git apply --check` ile denetler ve uygular; biri uymuyorsa derleme durur. Yeni sürüme geçerken aynı düzeltmeyi içeren yama kaldırılır.
- `-x <no>` bir yamayı dışarıda bırakır (testler için), yinelenebilir. `0002`'nin üzerine `0004`–`0006`, `0009`, `0012`–`0014` ve `0018`–`0021`; `0004`'ün üzerine `0005`, `0009`, `0012`, `0014` ve `0019`–`0021`; `0005`'in üzerine `0012`; `0014`'ün üzerine `0019` ve `0020`; `0019`'un üzerine `0020` kuruludur, birlikte çıkarılırlar. Kalan her yama tek başına çıkar. Betik bu yamaların işlev ve parametrelerini kullandığı için P-CSCF `0004`, `0014` veya `0019` olmadan açılmaz; denemede o satırlar betikten çıkarıldı.
- `0002` ve `0004` dışındaki yirmi yamanın her biri (üzerine kurulu olanlarla) çıkarıldı ve testi başarısız oldu [DENEY]. Etkisi bir yarış olan `0010` ve `0016`'nın testinde P-CSCF'nin `BYE`'dan, S-CSCF'nin 401'den sonra 0,3 s durması sağlanır (`tests/ims/cscf/hold_after_send.cpp`, `LD_PRELOAD`); böylece eksiklik her koşuda görülür.
- **Betik ve derleme birbirine bağlıdır.** Betikler yamaların getirdiği işlevleri çağırır; başka bir derlemeyle açılırlarsa hata yalnızca bilinmeyen bir komut olurdu. Birimler başlattıkları derlemenin adını `-A KAMAILIO_<commit>_<yama özeti>` ile verir, `common.inc` gereken adı arar. Uymazsa süreç `cannot open included file: "/these-scripts-need-the-kamailio-build/<commit>-<yama özeti>"` ile biter. Testler `GSTACK_KAMAILIO`'nun adını `build_kamailio.sh --print-prefix` ile karşılaştırır ve iki adı yazıp başarısız olur; bir yaması eksik derleme `GSTACK_KAMAILIO_ANY=1` ile denenir. Yamalar değişince ad üç birimde ve `common.inc`'te yenilenir (`units_test.py` denetler).

**Algoritma seçimi.** `ims_ipsec_pcscf`, telefonun listesinden `ipsec_preferred_alg` ve `ipsec_preferred_ealg` ile eşleşen teklifi seçmelidir. İkisi birlikte verilince seçim çalışmaz: `sec_agree.c`'deki `parse_sec_agree`, bulunan eşleşmeyi her parametrede sıfırlar, iki koşul hiç aynı anda doğru olmaz ve listedeki **son** teklif kalır. `0001` tercihi parametre başına değil teklif başına (virgülde) denetler; `ealg` taşımayan teklif `null` sayılır. Tercih listede yoksa davranış değişmez, son teklif seçilir. `prot` ve `mod` göndermeyen telefonlarda da çalışır.

Ölçüm [DENEY]: yamalı Kamailio, 5.2'deki altı teklif sırasında, altı birleşimin 720 sıralamasının hepsinde ve tercihin listedeki her yerinde `hmac-sha-1-96` / `null` seçti; altı telefon sırasıyla ESP'li kayıt tamamlandı. Yamasız derlemede aynı test başarısız oldu: seçim Huawei sırasında `hmac-md5-96` / `null`, Nokia–Android 11 sırasında `hmac-sha-1-96` / `aes-cbc`'dir.

Modüller (28):

| Süreç | Modüller |
|---|---|
| Ortak | `kex corex tm tmx sl rr pv maxfwd textops textopsx siputils sanity xlog ctl cdp cdp_avp` |
| P-CSCF | `ims_dialog ims_usrloc_pcscf ims_registrar_pcscf ims_ipsec_pcscf ims_qos` |
| I-CSCF | `db_text ims_icscf` |
| S-CSCF | `presence ims_dialog ims_usrloc_scscf ims_registrar_scscf ims_auth ims_isc` |

`presence` yalnızca kitaplık olarak yüklenir (veritabanı adresi verilmez); `ims_registrar_scscf` onsuz başlamaz [DENEY]. SQL sunucusu gerekmez: I-CSCF'nin üç küçük tablosu `db_text` dosyalarındadır, kayıt ve arama durumu bellektedir (`db_mode` 0).

Derleme, `scripts/ims/build_kamailio.sh` ile:

```
git fetch --depth 1 https://github.com/kamailio/kamailio <commit>
git apply scripts/ims/patches/*.patch
cmake -S <kaynak> -B <derleme> -DCMAKE_BUILD_TYPE=Release -DBUILD_DOC=OFF \
      -DCMAKE_INSTALL_PREFIX=/opt/gstack/kamailio/<commit ilk 10 hane>-<yama özeti ilk 8 hane> \
      -DMODULE_GROUP_NAME=" " -DINCLUDE_MODULES="<28 modül>"
make -C <derleme> -j$(nproc) all && make -C <derleme> install DESTDIR=<çalışma dizini>/stage
```

- Betik, alınan ağacın commit değerini sabitle karşılaştırır, farklıysa durur. Kurulum dizininin adında commit ve yama özeti (SHA-256) bulunduğu için eski sürüm yanında durur; geri dönüş, birimlerin ve betiklerin o sürüme ait olanlarla değiştirilmesidir. Yolu `build_kamailio.sh --print-prefix` yazar; birimlerdeki (6.6) aynı olmalıdır.
- Ölçüm: 56 s (yapılandırma ve `make -j12 all`), 28 modül, 18 MB; `kamailio -v` → `kamailio 6.1.6 (x86_64/linux) 45d57b-dirty` (`-dirty`: yamalar). Ölçüm x86-64 dizüstündedir; arm64 paketleri `orin-nx.md` 2.2'dedir.
- Derleme bağımlılığı: `libmnl-dev` (Ubuntu 22.04: 1.0.4-3build2) sistemde kurulu değildir. Geliştirmede root gerekmez: imzalı paket kullanıcı dizinine açılır; sisteme kurulum (root) `plan/roadmap.md` H1'dedir. `bison`, `flex`, `libssl-dev`, `libxml2-dev` kuruludur.

**Kurulum.** P-CSCF `CAP_NET_ADMIN` ile koşar; ikilisini, bir modülünü ya da betiğini değiştirebilen herkes bu yetkiyi alır. Bu yüzden `platform.md` 2.8'deki düzen burada da geçerlidir: Kamailio, `gen_site.py` ve yapılandırma root'a aittir, kullanıcı `/opt/gstack` altında hiçbir şeyi yazamaz. Betik kullanıcı olarak derler ve sonucu çalışma dizininde bırakır; root yalnızca bitmiş dosyaları kopyalar, derleme betiği çalıştırmaz (`sudo make install` kullanılmaz). 2.8'deki komutlardan sonra deponun kökünde, sürüm, betik veya yapılandırma her değiştiğinde yeniden:

```sh
scripts/ims/build_kamailio.sh
V=$(scripts/ims/build_kamailio.sh --print-prefix)
sudo install -d -o root -g root -m 755 /opt/gstack/kamailio "$V"
sudo cp -RT --remove-destination "${XDG_CACHE_HOME:-$HOME/.cache}/gstack-kamailio/stage$V" "$V"
sudo chmod -R u=rwX,go=rX "$V"
sudo install -d -o root -g root -m 755 /opt/gstack/scripts/ims \
  /opt/gstack/configs/kamailio /opt/gstack/configs/kamailio/db
sudo install -o root -g root -m 755 scripts/ims/gen_site.py /opt/gstack/scripts/ims/
sudo install -o root -g root -m 644 configs/kamailio/*.cfg configs/kamailio/*.inc \
  configs/kamailio/*.in configs/kamailio/site.yaml /opt/gstack/configs/kamailio/
sudo install -o root -g root -m 644 configs/kamailio/db/*.in /opt/gstack/configs/kamailio/db/
```

- Kullanıcının yazabildiği yer yalnızca çalışma dizinidir (`-w`, varsayılan `~/.cache/gstack-kamailio`). Betik `/opt` altına yazmaz; `-r <dizin>` testler içindir ve kullanıcının dizinine kurar.
- `gen_site.py`, `core.yaml`'ı `/opt/gstack/configs/core/`'da arar (`--core` ile değişir). Çıktısı `/run/gstack-ims/`, P-CSCF'nin betiğinin parçasıdır (`site.inc`); bu yüzden IMS eki onu root olarak çalıştırır (`ExecStartPre=-+…`) ve dizin root'a aittir.

### 6.3 Yapılandırma

Kaynak dosyalar `configs/kamailio/` altındadır:

| Dosya | İçerik |
|---|---|
| `site.yaml` | Yalnızca IMS sunucusunun bildiği değerler: ülke kodu, ulusal ve uluslararası önek, test numarası (10.1), `max_nonce_reuse` (20), kayıt süresi (3600 s) |
| `common.inc` | Ortak modüller ve parametreler |
| `pcscf.cfg`, `icscf.cfg`, `scscf.cfg` | Süreç betikleri; değerleri üretilmiş `site.inc`'ten alır |
| `*.xml.in`, `db/*.in`, `hosts.in` | Üretilen dosyaların şablonları: Diameter eşi, I-CSCF tabloları (`s_cscf`, `s_cscf_capabilities`, `nds_trusted_domains`, `version`), ad çözümü (`<alan adı>` ve `core.<alan adı>` → 127.0.0.1) |

**`core.yaml`'dan Kamailio'ya geçiş.** Çekirdekle ortak değerlerin tek kaynağı `configs/core/core.yaml`'dır; `configs/kamailio/`'da yinelenmez. `scripts/ims/gen_site.py` iki YAML dosyasını `python3-yaml` ile okur ve `/run/gstack-ims/`'e `site.inc`, üç `*.xml`, `db/` ve `hosts` yazar:

| `core.yaml` anahtarı | Üretilen değer |
|---|---|
| `plmn.mcc`, `plmn.mnc` | IMS alan adı `ims.mnc<3 hane>.mcc<3 hane>.3gppnetwork.org`: `site.inc`, XML'deki kimlikler ve Realm, `hosts` |
| `pcscf` taşıyan DNN'in `pcscf`'i | P-CSCF'nin dinleme adresi ve `ipsec_listen_addr` |
| `ims.require_ipsec` | `site.inc`'te `ims.require_ipsec = 1` veya `0`; Kamailio'nun özel genel değişkenidir, betik `$sel(cfg_get.ims.require_ipsec)` ile okur [DENEY] |
| `ims.scscf_name` | S-CSCF'nin adı, dinleme adresi ve portu; `s_cscf` tablosu |
| `ims.diameter.address`, `.port` | XML'deki çekirdek eşi |
| `ims.diameter.idle_s` | Aktarılmaz; `Tc`'nin (5 s) en az üç katı olduğu denetlenir |
| `ims.media_types` | P-CSCF'nin medya politikası (3.4), PCF ile aynı liste |
| `ims.test_address` | Test numarasının yönlendirildiği adres |
| `ims.enabled`, `ims.down_hold_s` | Yalnızca çekirdek kullanır. `enabled` kapalıysa dosya üretilmez |

- **Ne zaman çalışır:** çekirdeğin her başlangıcından hemen önce, `gstack-core` biriminin IMS ekindeki `ExecStartPre=` ile (6.6). CSCF yeniden başlayınca çalışmaz. Böylece CSCF'ler her zaman çalışan çekirdeğin okuduğu değerleri kullanır; `core.yaml`'daki değişiklik ikisine de çekirdek yeniden başlayınca geçer.
- **Denetim:** `site.yaml`'da bilinmeyen anahtar, eksik veya aralık dışı değer hatadır. `pcscf` tam bir DNN'de bulunmalı ve `tun_address`'e eşit olmalıdır. Test numarası verilip `ims.test_address` verilmemişse hatadır. Hataların tümü `dosya: anahtar: neden` biçiminde yazılır.
- **Hatada:** eski çıktı her şeyden önce silinir; yeni dosyaların her biri geçici adla yazılıp tek adımda yerine taşınır, `site.inc` en sondur. Böylece hata ne olursa olsun, betik yarıda öldürülse ya da `python3-yaml` bulunmasa da, eski değerler kalmaz; betik 1 döner [DENEY]. Çekirdek yine başlar, CSCF birimleri `site.inc` bulunmadığı için başlamaz: IMS `down` kalır, VoPS 0 olur, veri oturumları çalışır, sebep günlüktedir.
- **Çalışırken tutarsızlık:** Origin-Realm veya Origin-Host uyuşmazsa çekirdek CER'e 3010 döner (6.5), IMS `up` olmaz. `gen_site.py --check`, YAML dosyaları son üretimden beri değiştiyse farkı yazar ve 1 döner.

Adresler:

| Süreç | Dinleme |
|---|---|
| P-CSCF | UE yönü `10.46.0.1:5060` UDP ve TCP, korumalı portlar 5100–5163 ve 6100–6163; iç yön `127.0.0.1:5061` UDP |
| I-CSCF | `127.0.0.1:5060` UDP; ev ağının giriş noktası |
| S-CSCF | `127.0.0.1:5062` UDP; adı `sip:127.0.0.1:5062`, HSS'in UAA ve LIA'da verdiği Server-Name ile aynıdır |

Kamailio adları DNS'ten sorar ve kendi önbelleği açıkken `/etc/hosts`'a bakmaz [DENEY]. **Karar:** `use_dns_cache=off`; `hosts` dosyası systemd ile yalnızca bu birimlerin görünümüne bağlanır (6.6). Makinenin `/etc/hosts`'u ve DNS ayarı değişmez.

Davranışı belirleyen parametreler:

| Modül | Parametre | Değer | Sebep |
|---|---|---|---|
| `ims_ipsec_pcscf` | `ipsec_preferred_alg`, `ipsec_preferred_ealg` | `hmac-sha-1-96`, `null` | 2.4 |
| | `ipsec_unused_timeout` | 240 | Yanıtsız sınamanın takımı (`reg-await-auth`, 2.5) |
| | `ipsec_old_timeout` | 128 | Eski takım, yenisi kullanılınca; kalan ömrü bundan azsa yenisine geçilir (64 × T1, 2.5) |
| | `ipsec_extra_lifetime` | 30 | Takımın kayıttan uzun yaşadığı süre (2.5) |
| | `ipsec_max_connections`, `ipsec_client_port`, `ipsec_server_port` | 64, 5100, 6100 | 2.5 |
| | `ipsec_spi_id_range` | 200000 | Aynı anda duran SA takımlarının sınırı, 100 000 (2.5); varsayılan 1000 |
| | `ipsec_spi_id_start` | 1073741824 (2^30) | SPI'ların UE'ninkiyle çakışma olasılığını azaltır; 2^31'den küçük kalmalıdır |
| | `ipsec_listen_addr` | `10.46.0.1` | |
| `ims_registrar_pcscf` | `subscribe_to_reginfo`, `publish_reginfo` | 0, 0 | 6.4 |
| | `ignore_reg_state` | 1 | Kayıt, `reg` olayı beklenmeden etkin sayılır |
| | `is_registered_fallback2ip`, `ignore_contact_rxport_check` | 1, 0 | Telefon, kaydolduğu adres ve porttan tanınır; Contact taşımayan istekte de |
| | `pending_reg_expires` | 240 | Geçici SA'ların ömrü `reg-await-auth` (4 dakika) kadardır [24.229 §5.2.2.2, Tablo 7.8.1] |
| | `delete_delay` | 128 | Kayıt silmenin 200'ü yinelenebilsin: SA'lar sunucu işlemi (64 × T1) bitene kadar durur (2.5) |
| `ims_dialog` | `dlg_extra_hdrs` | `Reason: SIP;cause=503;text="Service Unavailable"` | P-CSCF'nin kendi BYE'ında; modül aramayı yalnızca PCF kaynağı alınca ya da reddedince bitirir [24.229 §5.2.8.1.2] |
| `ims_usrloc_pcscf` | `match_contact_host_port` | 1 | AKA'lı her yenileme ayrı kayıt ve ayrı SA takımıdır |
| | `expires_grace`, `timer_interval` | 0, 5 | Varsayılan `expires_grace` 3600 s'dir: süresi dolan kaydın SA'ları bir saat daha kalır ve port havuzu yetmez [DENEY] |
| `ims_auth` | `registration_default_algorithm` | `AKAv1-MD5` | 2.4 |
| | `max_nonce_reuse` | 20 (`site.yaml`) | 2.5 |
| | `auth_used_vector_timeout` | 3600 | Nonce'un yeniden kullanılabildiği süre (2.5) |
| | `auth_vector_timeout` | 240 | `reg-await-auth` [24.229 Tablo 7.8.1]; varsayılan 60 |
| | `av_request_at_once`, `av_request_at_sync` | 1, 1 | Tek vektör; SQN boşa harcanmaz |
| `ims_registrar_scscf` | `default_expires`, `max_expires`, `min_expires` | 3600, 3600, 600 | 2.5 |
| `ims_qos` | `include_rtcp_fd` | 1 | RTCP portu `Flow-Description`'da yer alır |
| Çekirdek | `shm_mem_size` | 256 (P-CSCF) | Aşağıda |
| | `children`, `tcp_children` | 1, 1 | Dinleme soketi başına süreç; P-CSCF 144 süreç, 70 MB PSS [DENEY] |

- **Paylaşımlı bellek (P-CSCF):** açılışta 18 MB'tır; 100 000 SPI çifti bunun içindedir. Üstüne belirleyici olan SIP işlemleridir: her biri son yanıttan sonra 128 s durur (`wt_timer`, 2.5). Bir kayıt, `reg` aboneliği ve kayıt silme turu 0,098 MB bırakır. Ölçüm [DENEY]: 32 telefon, telefon başına 10 s'de bir tur (saniyede 3,2) 58 MB'ta, saniyede 15,5 tur 213 MB'ta durağanlaştı. Sınır = (256 MiB − 18 MB) / (0,098 MB × 128 s) = saniyede 20 tur, yani 10 s'de bir kaydolup silinen 200 telefon. Kamailio'nun varsayılanı olan 64 MiB saniyede 4 turda dolardı. Yalnızca dokunulan sayfalar RAM kaplar.
- **`ipsec_receive`**, korumalı porta gelen her mesajda, yanıtlar dahil, her şeyden önce çağrılır. Mesajın takımını P-CSCF'nin kendi kaydında arar: UE'nin adresi ve iki port, `port_uc` → `port_ps` ya da `port_us` → `port_pc` [33.203 §7.1 kural 1 ve 4]. Bulunan bir takımın portları arasında çekirdek ESP'den çıkmayan paketi atar; bulunmazsa mesaj yanıtsız atılır, hiçbir şey saklanmaz ya da silinmez. Security-Client ve Security-Verify kanıt sayılmaz: gerçek bir takımın değerlerini taşıyan ESP'siz 50 istek (REGISTER, SUBSCRIBE, INVITE, OPTIONS, ACK) ve bir sahte yanıt, `net.sh`'ın kuralı (`core-network.md` 6.7) yokken de atıldı, telefonun kaydı ve takımı değişmedi [DENEY]. Betik dönüş koduna göre davranır:

| Kod | Durum | Betik |
|---|---|---|
| −1 | Takım yok; ya da henüz kaydı olmayan takımdan REGISTER dışında bir mesaj [33.203 §7.4.2a] | Yanıtsız atar |
| −2 | Sınamanın yanıtı Security-Client'ı ya da Security-Server'daki SPI ve portları yinelemiyor [24.229 §5.2.2.2 3a] | 494 ve Security-Server [RFC3329 §2.3.1] |
| −3 | REGISTER'ın IMPI'si takımın sınanan IMPI'si değil [24.229 §5.2.2.2 3c] | 403 |

REGISTER'ın Via'sındaki adres kaynak adres değilse 400 döner [33.203 §7.1 kural 2].

- `ipsec_receive`, `t_newtran`'dan sonra yinelenir: ikinci çağrı 100 dahil bütün yanıtların yolunu o takıma bağlar (2.5; 6.2, `0005`). `pcscf_save_pending` bundan sonradır ve kaydın SPI ile portlarını başlıklardan değil takımın kaydından alır.
- Kamailio'nun korumalı porttan gönderdiği her mesajda takım yeniden aranır; yoksa mesaj gönderilmez, `tm` yinelemeyi bırakır (`0021`). TCP'de çekirdeğin kendi yinelediği segmentleri bu göremez; onları `net.sh`'ın çıkış kuralı atar (`core-network.md` 6.7).
- `ipsec_forward`, telefona giden her **istekte** zorunludur: gönderen soketi ve takımı seçer, Via ile Record-Route'a `port_ps`'i yazdırır. Çağrılmayınca NOTIFY ve OPTIONS telefona ulaşmadı, gönderene 477 döndü, çekirdek paketi attı (`XfrmOutNoStates`) [DENEY]. Betik onu yanıtlarda da çağırır, ama yanıtın ulaşması buna bağlı değildir: çağrılmadan ve 401'de `ipsec_create`'ten önce çağrılarak kayıt, yenileme ve arama UDP ve TCP'de tamamlandı [DENEY].
- Bayraklar `0x183`'tür. Gelen istek, telefonun kullanmaya başladığı en yeni SA takımından gönderilir (`0004`); yanıtta takımı isteğin kaynak portu seçer: eski takımdan gelen INVITE'ın 180'i, yeni takım kurulmuşken de eskisinden gitti [DENEY].
- `ipsec_create` bayrağı 1'dir: aynı UE'nin yanıtsız takımlarını siler (`0002`), 0 ile silinmezler. 401'in telefona ulaşması bu bayrağa bağlı değildir [DENEY].

### 6.4 Standarttan sapmalar ve gerçek telefon

Seçilen yazılımın, 6.2'deki yamalarla, standarttan ayrıldığı yerler ([KAMAILIO] kaynağı ve 6.7). Son sütun, gerçek telefonun kaydı ve araması açısından sonuçtur. Yamalarla kapananlar ikinci tablodadır.

| Konu | Standart | Kamailio 6.1 | Telefon açısından |
|---|---|---|---|
| Özet algoritması | `AKAv2-SHA-256` üstte, `AKAv1-MD5` altta iki sınama [33.203 §6.1.1] | `AKAv1-MD5`, `AKAv2-MD5`, `MD5`; `AKAv2-SHA-256` yok (`ims_auth`) | Etkisi beklenmez: standart `AKAv1-MD5`'i Rel-17 öncesiyle uyumluluk için korur; yakalanmış 401 tek `AKAv1-MD5` sınaması taşır ve aynı kurulumda Huawei Nova 7 kaydolmuştur [O5GS-I] #564. Yalnızca `AKAv2-SHA-256` kabul eden bir telefon kaydolamaz |
| ESP algoritmaları | `aes-gcm`, `aes-gmac` listede; SHA-1 ve `aes-cbc` geriye uyumluluk için [33.203 Ek H] | `hmac-md5-96`, `hmac-sha-1-96`; `aes-cbc`, `des-ede3-cbc`, `null`. `aes-gcm` ve `aes-gmac` yok | Yakalanmış hiçbir telefon teklifi ve Android'in varsayılanı GCM/GMAC içermez (5.2). Yalnızca onları sunan bir telefon kaydolamaz (2.3) |
| Security-Server | P-CSCF'nin desteklediği **sabit listenin tamamı**; UE seçer ve listeyi Security-Verify'da geri gönderir [24.229 §5.2.2.2], [33.203 §7.2], [RFC3329 §2.3.1] | UE'nin önerisine göre seçilmiş tek birleşim; seçim `0001` yamasıyla düzeltilir (6.2) | UE tek seçeneği alır; liste yeterlidir |
| Security-Verify | Gönderilen listeyle karşılaştırılır, farklıysa ret [33.203 §7.2] | SPI ve portlar karşılaştırılır (6.3), algoritma adları karşılaştırılmaz | Etkisi yok. Algoritma düşürme saldırısı fark edilmez; sunulan tek birleşim olduğu için düşürülecek seçenek de yoktur |
| Korumasız REGISTER | Her zaman AKA [33.203 §7.4.0] | Nonce yeniden kullanımı açıkken eski nonce'u kabul eder [DENEY] | Etkisi yok; betikteki `integrity-protected` kuralı kapatır (2.5) |
| SPI | P-CSCF'ninkiler UE'ninkinden farklı olmalı [33.203 §7.1] | Karşılaştırılmaz | 32 bitlik rastgele çakışma; o kayıt başarısız olur, UE yineler |
| P-CSCF'nin `reg` aboneliği | İlk kaydın 200'ünden sonra zorunlu [24.229 §5.2.3] | Modül abone olabilir, ama gelen NOTIFY'dan kaydı ve SA'yı silmez [DENEY] | Etkisi yok; kapalıdır |
| Sinyalleşme yolu aboneliği | İsteğe bağlı [29.214 §4.4.5] | `Rx_AAR_Register` oturumu ilk kaydın süresine bağlar: telefon yenilemiş olsa da 3240 s sonra STR gönderir ve abonelik kalkar [DENEY] | Etkisi yok; kullanılmaz, yerine RTR ve ASR (2.6) |
| RAR | PCF olayları RAR ile bildirir [29.214 §4.4.6] | RAR'a yanıt verilmez | PCF RAR göndermez; akış kaybı ASR'dir |
| Ağın başlattığı BYE | UE'nin SA'sından gider | Arayan UE'ye korumasız 5060'tan gider; UE onu kabul etmez (`master` 817e5f3e59 ile düzelmiş) | Radyosu kopan arayan için etkisi yok; bağlıyken yalnızca ses akışını kaybeden arayanda arama açık kalırdı. **Karar:** `event_route[tm:local-request]`, giden BYE'ı UE'nin SA takımına çeker. Arama sırasındaki ASR'de iki `ims_client` de BYE'ı SA üzerinden aldı, yenilemeden sonra da [DENEY] |
| Bant genişliği yönü | UL, UE'ye gönderilen SDP'den [29.513 Tablo 7.2.3-1] | İki UE için aynı | Etkisi yok; PCF `Codec-Data`'dan hesaplar (3.3) |
| `Codec-Data`'da SDP'nin yönü | Gerçek yön [29.214 §5.3.7] | Aranan tarafın re-INVITE'ında ters [DENEY] | Etkisi yok; PCF sahibini porttan bulur (3.3) |
| Kapatılan medya bileşeni | Gönderilmeyen `Media-Component-Description`'ın önceki bilgisi geçerli kalır, kaldırma `Flow-Status` `REMOVED` ile bildirilir [29.214 §5.3.16] | Teklifte veya yanıtta portu 0 olan bileşeni AAR'a hiç koymaz (`ims_qos/rx_aar.c`, `add_media_components`) [KAMAILIO], [DENEY] | Etkisi yok. **Karar:** standarttan bilinçli sapılır: PCF her AAR'ı oturumun tam listesi sayar ve AAR'da olmayan bileşenin kurallarını siler; standarda uyulsaydı kapatılan medyanın 5QI 1 akışı arama bitene kadar kalırdı. SDP'siz yanıtta `Rx_AAR` çağrılmaz: modül o AAR'ı SDP'den değil kendi akış kaydından kurar, kayıt boşsa AAR bileşensiz gider ve bütün kurallar silinirdi |

Yamalarla kapananlar. Parantez içindeki ad, `ims_client`'ın (K22) o sapmaya verdiği addır:

| Konu | Standart | Yamasız Kamailio | Yama |
|---|---|---|---|
| `port_ps` (`server_port_change`) | Bütün IMPU'lar silinene kadar değişmez [33.203 §7.1 NOT 7, §7.4.0] | AKA'lı her yenilemede ve kayıt sürerken korumasız başlayan her kayıtta yeni `port_ps` | `0002`, `0006` |
| Telefona giden isteğin Via'sı (`via_port`) ve Record-Route'u (`route`) | `port_ps` [24.229 §5.2.6.4.3] | İkisinde de `port_pc`: `port_uc` → `port_pc` için SA olmadığından aranan telefon yanıt veremez | `0003` |
| Yenilemede 401 ile 200 arası (`traffic_on_new_sa`) | Yeni SA'lar yalnızca REGISTER taşır, UE başka mesajı atar [33.203 §7.4.1a] | Gelen istek yeni takımdan gider | `0004` |
| Yenilemenin reddi (`failure_on_new_sa`) | 403 eski SA'dan [33.203 §7.4.1a] | İsteğin geldiği yeni SA'dan | `0004` |
| P-CSCF'nin kendi ürettiği 100 | Korumalı portlardan korumasız mesaj çıkmaz [33.203 §7.1] | `port_ps` → `port_us`, ESP'siz çıkar ya da çekirdekte atılır; telefon INVITE'ı yineler | `0005` |
| Yanıtsız takımların temizliği | 401, o UE'nin geçici takımını siler; yanıt gelmezse takım `reg-await-auth` sonunda biter [24.229 §5.2.2.2] | 401 bütün UE'lerin kayda bağlı olmayan takımlarını siler: iki telefonun çakışan yenilemelerinden biri başarısız olur. Telefon geri gelmezse takım kalır | `0002` |
| SA ömrü | Kayıt süresi + 30 s; yeni SA kullanılınca eskisi 64 × T1 = 128 s sonra, korumasız başlayan kayıttan sonra hemen silinir; bitmesine 128 s kalan eski takımdan yenisine geçilir [24.229 §5.2.2.2, Tablo 5.2.2-1] | Her takım, onu kuran kaydın süresiyle birlikte biter, istekler sonuna kadar eskisinden gider | `0014`, `0019`, `0020` |
| Korumalı porta ESP'siz gelen mesaj | Alınmaz; takımı SA tablosunda aranır [33.203 §7.1 kural 4] | Takım göndericinin Security-Client ve Security-Verify başlıklarından tanınır: kendi portlarını yazan ESP'siz REGISTER kaydolur, ardından ESP'siz istek kabul edilir | `0004` |
| Korumalı porttan ESP'siz çıkan mesaj | Çıkmaz [33.203 §7.1] | Takımı biten telefona yanıtsız kalan NOTIFY düz UDP ile yinelenir | `0021` |
| REGISTER'ın IMPI'si | Takımın sınanan IMPI'si değilse 403 [24.229 §5.2.2.2 3c] | Karşılaştırılmaz, S-CSCF'ye `integrity-protected="yes"` ile gider | `0012` |

`ims_client`'ın varsayılanı katıdır, yani yalnızca standardı bilen telefon gibi davranır; `sip.tolerate` listesinde adı geçen sapmayla sürdürür. İki durumda da gördüğü sapmayı `deviation` olayıyla yazar. K16'nın testleri katı kipte koşar ve hiçbirinde sapma görülmez [DENEY].

`AKAv2`'de özetteki parola RES değil, base64(HMAC(RES‖IK‖CK, `http-digest-akav2-password`))'dır ve HMAC özet algoritmasının işleviyle kurulur [RFC4169 §2.1]. `AKAv2-MD5` standardın istediği algoritma olmadığı için açılmaz.

**Telefonla uyumu kanıtlanamayan:** Rx üzerinden VoNR. Kullanılacak telefonun modeli belli olmadığı için teklifi ilk kayıtta saklanır (10.2).

### 6.5 Diameter arayüzü

**Karar:** PCF ile P-CSCF arasında Rx, HSS işlevi ile I/S-CSCF arasında Cx kullanılır. N5 seçilmedi: `ims_qos_n5` modülü yalnızca `master`'dadır (2026-12-10) ve Cx için Diameter yine gerekir. Rx, 5GC'de standarttır [23.501 §4.4.3].

**Karar:** Diameter için genel kütüphane kullanılmaz; gereken sunucu alt kümesi `src/core/dia/`'da yazılır. Bakılan tek genel C/C++ kütüphanesi freeDiameter'dır:

| | Durum | Kaynak |
|---|---|---|
| Ubuntu paketi `libfreediameter-dev` 1.2.1 | Projenin desteklediği tek sürüm 2.0.1'dir (2026-12-11); CVE-2026-154164 2.0.0'da giderilmiştir | [FREEDIAMETER] `SECURITY.md` |
| Yerel arayüzde dinleme | 2.0.1'de `AllowLoopbackListenOn` verilmezse yok sayılır | [FREEDIAMETER] `doc/freediameter.conf.sample` |
| Thread modeli | Kendi thread'leri (`AppServThreads` varsayılan 4); çekirdeğin tek thread'li kontrol düzlemine kuyrukla bağlanması gerekir | Aynı dosya, `core-network.md` 7.1 |
| Kararlılık | Paylaşımlı kütüphane sürümü üç yayında 7 → 13 → 15 | [FREEDIAMETER] |

gStack'in ihtiyacı yerel TCP üzerinde üç eş, üç temel ve sekiz uygulama komutudur; yönlendirme, TLS, SCTP ve eş keşfi yoktur.

**Taşıma ve temel protokol** [RFC6733]:

| Konu | Değer |
|---|---|
| Dinleme | `gstack-core`, TCP `127.0.0.1:3868`; `core-ctrl` thread'inin `epoll`'unda |
| Kimlik | Origin-Host `core.<alan adı>`, Origin-Realm `<alan adı>`; eşler `pcscf.`, `icscf.`, `scscf.<alan adı>` |
| CER / CEA | Kamailio'dan: Origin-Host, Origin-Realm, Host-IP-Address, Vendor-Id, Product-Name, Supported-Vendor-Id, Vendor-Specific-Application-Id. CEA'da zorunlu: Result-Code 2001, Origin-Host, Origin-Realm, Host-IP-Address, Vendor-Id, Product-Name (M biti 0) [RFC6733 §5.3.2] ve Vendor-Specific-Application-Id{Vendor-Id 10415, Auth-Application-Id = eşin uygulaması} [29.214 §5.2]. Tanınmayan eşe veya Realm'e 3010, ortak uygulama yoksa 5010 [RFC6733 §7.1.3, §7.1.5] |
| DWR / DWA | Kamailio boşta `Tc` = 5 s sonra gönderir. Çekirdek 15 s mesaj almazsa bağı kapatır (karar: 3 × `Tc`) |
| DPR / DPA | Yanıtlanır, bağ kapanır; kopma sayılır. Süreç ölmeden kopan bağın kuralı 2.6'dadır |
| Yeniden bağlanma | Kamailio `Tc` aralığıyla kendisi dener |
| Bilinmeyen komut | 3001 |
| Bilinmeyen, M bitli AVP | 5001 ve Failed-AVP [RFC6733 §7.1.5]. Bilinenler: [RFC6733 §4.5], [29.229 §6.3] ve [29.214 Tablo 5.3.0.1] tablolarının tamamı; aşağıda okunmayan bilinen AVP sessizce atlanır |
| Bozuk uzunluk | Bağ kapatılır. Çözücü `Result<T>` döndürür, süreci durdurmaz |

Kamailio'nun M bitiyle gönderdiği, gStack'in okumadığı AVP'ler [DENEY]: AAR'da Vendor-Specific-Application-Id, Subscription-Id, Authorization-Lifetime, Auth-Grace-Period, Session-Timeout, Specific-Action, Flow-Status, Flow-Usage, Max-Requested-Bandwidth-UL/DL; STR'de Vendor-Specific-Application-Id, AF-Application-Identifier. Service-Info-Status da M bitlidir, ama yalnızca SDP yanıtı olmayan AAR'da gönderilir [KAMAILIO]; gStack'in akışında görülmedi. Bunlardan birine 5001 dönmek her aramayı düşürürdü.

**Her mesajda zorunlu ortak AVP'ler:**

| Mesaj | AVP'ler | Kaynak |
|---|---|---|
| UAA, MAA, SAA, LIA | Session-Id (istekteki), Vendor-Specific-Application-Id{10415, 16777216}, Auth-Session-State 1 (`NO_STATE_MAINTAINED`), Origin-Host, Origin-Realm; Result-Code **veya** Experimental-Result{10415, kod}, ikisi birlikte değil | [29.229 §6.1, §6.2] |
| RTR | Session-Id (yeni, `core.<alan adı>;<sayı>;<sayı>`), Vendor-Specific-Application-Id{10415, 16777216}, Auth-Session-State 1, Origin-Host, Origin-Realm, Destination-Realm, Destination-Host, User-Name, Deregistration-Reason | [29.229 §6.1.9], [29.228 Tablo 6.1.3.1] |
| AAA | Session-Id, Auth-Application-Id 16777236, Origin-Host, Origin-Realm; Result-Code veya Experimental-Result | [29.214 §5.6.2] |
| STA | Session-Id, Origin-Host, Origin-Realm, Result-Code | [29.214 §5.6.6] |
| ASR | Session-Id, Origin-Host, Origin-Realm, Destination-Realm, Destination-Host, Auth-Application-Id 16777236, Abort-Cause | [29.214 §5.6.7] |

**Cx** (uygulama 16777216; alan adları [29.229 §6.3]):

| Komut | Yön | Okunan alanlar | Yanıt alanları | İç çağrı |
|---|---|---|---|---|
| UAR 300 | I→HSS | User-Name (IMPI), Public-Identity, Visited-Network-Identifier, User-Authorization-Type (yoksa 0) | Aşağıdaki tablo | `ImsSubscriberData::authorize` |
| MAR 303 | S→HSS | User-Name, Public-Identity, Server-Name, SIP-Auth-Data-Item{SIP-Authentication-Scheme, eşitlemede SIP-Authorization = RAND (16 bayt)‖AUTS (14 bayt)} | Result-Code; **User-Name ve Public-Identity** (yoksa S-CSCF 403 verir); SIP-Number-Auth-Items 1; SIP-Auth-Data-Item{SIP-Item-Number, SIP-Authentication-Scheme `Digest-AKAv1-MD5`, SIP-Authenticate = RAND‖AUTN 32 bayt ikili, SIP-Authorization = XRES ikili, Confidentiality-Key, Integrity-Key} | `auth_vector`; S-CSCF adı bu anda atanır |
| SAR 301 | S→HSS | User-Name, Public-Identity, Server-Name, Server-Assignment-Type (ilk kayıt 1, yenileme 2, kayıt silme 5), User-Data-Already-Available | Result-Code; User-Data: `IMSSubscription` XML'i (aşağıda). Tür 1 ve 2 kayıt durumundan bağımsız kabul edilir; tür 4, 5 ve 8 kaydı ve S-CSCF adını, tür 9 ve 10 kayıt yoksa adı siler [29.228 §6.1.2.1] | `assign_scscf` |
| LIR 302 | I→HSS | Public-Identity: `sip:+…@<alan adı>` veya `tel:+…` | Result-Code ve Server-Name; hata kodları aşağıda | `locate` |
| RTR 304 | HSS→S | – | Ortak AVP'lere ek: **tüm** Public-Identity'ler, Deregistration-Reason{Reason-Code 0, Reason-Info}. Yalnızca kayıtlı abone için gönderilir, RTA beklenir | `deregister` |

UAA'nın içeriği [29.228 §6.1.1.1]:

| Durum | Sonuç | Server-Name |
|---|---|---|
| Kayıt (tür 0), atanmış S-CSCF yok | Experimental-Result 2001 | **Yok** |
| Kayıt, S-CSCF atanmış (kimlik doğrulama sürüyor veya kayıtlı) | Experimental-Result 2002 | Var |
| Kayıt silme (tür 1), S-CSCF atanmış | Result-Code 2001 | Var |
| Kayıt silme, atanmış S-CSCF yok | Experimental-Result 5003 | Yok |
| Yetenek sorgusu (tür 2) | Result-Code 2001 | Yok; betik bu türü kullanmaz |

İlk satır ölçüldü: I-CSCF, ad gelmeyince `s_cscf` tablosundaki S-CSCF'yi seçti [DENEY]. `authorize` bu ayrımı `ScscfInfo` ile verir: `name` boşsa atanmış S-CSCF yoktur. S-CSCF adı MAR'da atanır, SAR tür 4, 5 ve 8'de, RTR'de ve `link_lost`'ta silinir; bellekte tutulur, veritabanında sütunu yoktur.

Hata kodları [29.228 §6.1, §6.3.1], [29.229 §6.2.2]; hepsi Experimental-Result'tır, 5012 Result-Code'dur. Son sütun telefona giden SIP yanıtıdır [KAMAILIO]:

| Kod | Ne zaman | Hangi yanıtta | SIP |
|---|---|---|---|
| 5001 `USER_UNKNOWN` | IMPI veya IMPU yok | UAA, MAA, SAA, LIA | 403; LIA'da 604, SAA'da 500 |
| 5002 `IDENTITIES_DONT_MATCH` | IMPU bu IMPI'nin değil | UAA, MAA, SAA | 403; SAA'da 500 |
| 5003 `IDENTITY_NOT_REGISTERED` | Kayıt silmede atanmış S-CSCF yok; aranan kayıtlı değil | UAA, LIA | 403; LIA'da 480 |
| 5005 `IDENTITY_ALREADY_REGISTERED` | SAR'daki Server-Name atanmış olandan farklı, tür 0 değil [29.228 §8.1.2] | SAA (atanmış adla; `locate` verir) | 500 |
| 5006 `AUTH_SCHEME_NOT_SUPPORTED` | İstenen yöntem `Digest-AKAv1-MD5` değil | MAA | 403 |
| 5012 `UNABLE_TO_COMPLY` | Veritabanı veya vektör üretimi hatası; SAR tür 0'da Server-Name atanmış olan değil [29.228 §8.1.2] | Hepsi | UAA ve LIA'da 500, MAA'da 403, SAA'da 500 |

5004 (dolaşım) kullanılmaz: ziyaret edilen ağ her zaman ev ağıdır.

**Kullanıcı profili** (User-Data) [29.228 Ek B.2, Ek E Tablo E.2]:

```xml
<?xml version="1.0" encoding="UTF-8"?>
<IMSSubscription>
  <PrivateID>001010000000001@ims.mnc001.mcc001.3gppnetwork.org</PrivateID>
  <ServiceProfile>
    <PublicIdentity><BarringIndication>0</BarringIndication><Identity>sip:+447700900123@ims.mnc001.mcc001.3gppnetwork.org</Identity></PublicIdentity>
    <PublicIdentity><BarringIndication>0</BarringIndication><Identity>tel:+447700900123</Identity></PublicIdentity>
    <PublicIdentity><BarringIndication>1</BarringIndication><Identity>sip:001010000000001@ims.mnc001.mcc001.3gppnetwork.org</Identity></PublicIdentity>
  </ServiceProfile>
</IMSSubscription>
```

- **Sıra:** varsayılan ve yasaklı olmayan IMPU ilk, diğer yasaksızlar sonra, yasaklılar sonda (`core-network.md` 4.4, 8.2). S-CSCF kümedeki yasaklı olmayan ilk IMPU'yu varsayılan sayar [29.228 §6.5.1.1] ve P-Associated-URI'nin başına koyar [24.229 §5.4.1.2.2F]; Kamailio listeyi XML sırasıyla yazar ve yasaklıları atlar [DENEY].
- `BarringIndication` 1 olan IMPU, kayıt ve yeniden kayıt dışında hiçbir iletişimde kullanılamaz [29.228 Ek B.2.1]. Kamailio bu denetimi aramada kendiliğinden yapmaz: S-CSCF betiği, arayanın P-Asserted-Identity'si veya aranan IMPU yasaklıysa isteği 403 (arayan) ya da 404 (aranan) ile reddeder [24.229 §5.4.3.2, §5.4.3.3].
- `InitialFilterCriteria` isteğe bağlıdır ve yoktur; öğe sırası Tablo E.2'deki gibidir.

**Rx** (uygulama 16777236; alan adları [29.214 §5.3, §5.6]):

| Komut | Yön | Okunan alanlar | Yanıt alanları | İç çağrı |
|---|---|---|---|---|
| AAR 265 | P→PCF | Session-Id, Framed-IP-Address, AF-Application-Identifier, Media-Component-Description{Media-Component-Number, Media-Type, Codec-Data ×2, Media-Sub-Component{Flow-Number, Flow-Description ×4: RTP ve RTCP aynı alt bileşende}, RS/RR-Bandwidth} | Result-Code 2001; ret: Experimental-Result 5063 `REQUESTED_SERVICE_NOT_AUTHORIZED`, 5065 `IP-CAN_SESSION_NOT_AVAILABLE`, 5061 `INVALID_SERVICE_INFORMATION` | Yeni Session-Id → `create`, bilinen → `update` |
| STR 275 | P→PCF | Session-Id, Termination-Cause (1 normal, 4 ASR sonrası) | Result-Code 2001; bilinmeyen oturumda 5002 | `remove` |
| ASR 274 | PCF→P | – | Ortak AVP'ler; Abort-Cause 0 `BEARER_RELEASED` veya 2 `INSUFFICIENT_BEARER_RESOURCES`. ASA 2001 ve ardından STR beklenir; ASA 10 s'de gelmezse oturum silinir (2.6) | `AfEventSink` olayları |

- P-CSCF, AAA gelmeden SIP yanıtını iletmez. PCF, AAA'yı oturum bağlanınca hemen gönderir ve gNB'yi beklemez.
- `Specific-Action` listesindeki olaylar için RAR gönderilmez (6.4). `SUCCESSFUL_RESOURCES_ALLOCATION` dışarı çıkmaz; UE kaynağın hazır olduğunu NAS'tan öğrenir ve ön koşulla bildirir.
- `ImsStateSink`: `up` = üç eşin CER/CEA'sı tamam; `link_lost` = herhangi birinin bağı koptu; `down` = `link_lost`'tan `ims.down_hold_s` sonra (`core-network.md` 8.2). S-CSCF bağı olmadan kayıt, P-CSCF bağı olmadan arama yürümez.

### 6.6 Süreçler, başlatma, yetkiler

| Birim | Program ve yetki | Bağımlılık |
|---|---|---|
| `gstack-ims-scscf.service` | `kamailio -DD -f scscf.cfg`; `CapabilityBoundingSet=` boş | `BindsTo=gstack-core.service gstack-ims-pcscf.service`, `After=gstack-core.service` |
| `gstack-ims-icscf.service` | `kamailio -DD -f icscf.cfg`; `CapabilityBoundingSet=` boş | `BindsTo=` aynı, `After=gstack-core.service gstack-ims-scscf.service` |
| `gstack-ims-pcscf.service` | `kamailio -DD -f pcscf.cfg`; `AmbientCapabilities=CAP_NET_ADMIN`, `CapabilityBoundingSet=CAP_NET_ADMIN` | `BindsTo=gstack-core.service gstack-ims-icscf.service gstack-ims-scscf.service`, `After=` aynı üçü |
| `gstack-core.service.d/ims.conf` | Yalnızca IMS kuruluysa eklenir. `ExecStartPre=-+/opt/gstack/scripts/ims/gen_site.py` (6.3). `-`, betiğin hatasında çekirdeğin yine başlamasını sağlar. `+`, betiği root olarak çalıştırır: P-CSCF `/run/gstack-ims/site.inc`'i betiğinin parçası olarak yükler. Bu yüzden dizin root'a aittir, `RuntimeDirectory=` ile açılmaz; o, çekirdeğin kullanıcısına ait olurdu | `Upholds=` üç IMS birimi |

- Ortak: `Type=exec`, `DynamicUser=yes`, `AssertPathExists=/run/gstack-ims/site.inc`, `BindReadOnlyPaths=/run/gstack-ims/hosts:/etc/hosts`, birimin kendi `RuntimeDirectory=`'si (denetim soketi), CPU ataması `platform.md` 9.
- **Root gerekmez.** P-CSCF yalnızca `CAP_NET_ADMIN` ile başlar ve SA kurar; `CAP_NET_RAW` gerekmez. I- ve S-CSCF yetkisiz çalışır [DENEY]. `esp4` ve `xfrm_user` çekirdek modüllerini `net.sh` yükler (`core-network.md` 6.7).
- `BindsTo=`, bağlı olunan birim durunca bu birimi de durdurur; `Upholds=`, duran birimi yeniden başlatır [SYSTEMD]. Böylece CSCF'lerden biri veya çekirdek ölünce üçü birlikte temiz durumla başlar. Çekirdek, IMS birimlerine bağlı değildir: IMS çökmesi veri oturumlarını kesmez.
- Birimler, IMS eki ve `AssertPathExists=` dahil, `systemd-analyze verify` ile denetlendi (sıralama döngüsü yok); çalıştırılarak sınanmaları 10.1'dedir.
- Başlangıçta P-CSCF, kendi kurduğu SA ve politikaları siler; makinedeki başka IPsec ilişkilerine dokunmaz. `kill -9` sonrası kalan 16 SA ve 20 politika yeniden başlatmada 0'a indi [DENEY].
- **Karar:** `TimeoutStopSec=3`. Süren bir aramanın Rx oturumu varken P-CSCF SIGTERM ile durmaz: kapanırken STR'yi, kendisinden önce ölmüş olan CDP sürecine vermeyi bekler [DENEY]. Süre dolunca systemd onu öldürür; kalan SA'ları sonraki başlangıç siler.
- Günlük journald'dadır. **Karar:** `debug=1` ve `sip_parser_log=3`. 2'den başlayarak `ims_auth` nonce'u ve özeti günlüğe yazar; ikincisi, çözülemeyen mesajın yazılmasını önler. Adı bozuk bir başlıkta Kamailio bu ayara bakmadan mesajın kalanını yazıyordu; `0022` onu da ayara bağlar. Betikler `ck`, `ik` ve WWW-Authenticate içeriğini yazdırmaz. Testler, HSS'in verdiği anahtar ve nonce'ların hiçbirinin günlükte bulunmadığını, Authorization'dan önce yirmi ayrı bozuk satır taşıyan REGISTER'larla da denetler [DENEY].

### 6.7 Yerel deney

[DENEY] işaretli ifadeler, 6.2'deki commit'in bu makinede derlenip ayrı ağ ad alanında (`unshare -Urnm`) çalıştırılmasıyla ölçüldü. İlk ölçümler yamasız derlemeyledir (2026-12-23). K16 onları 6.2'deki yirmi iki yamayla, `net.sh`'ın korumalı port kuralları kurulu olarak, katı kipteki `ims_client` (K22) ve `fake_diameter` (K23) ile yineledi (2026-12-24); testler `tests/ims/cscf/` ve `tests/ims/alg_select/` altındadır. Tablo yamalı derlemenin sonucudur, yamasız sonuç ayrıysa belirtilir. Gerçek telefon ve gStack çekirdeği yoktur.

| Deney | Sonuç |
|---|---|
| ESP ile kayıt | 401 korumasız, ikinci REGISTER ve 200 ESP içinde; 4 SA, 8 politika. AKA'lı yenilemeden sonra 8 SA, 14 politika (sunucu portları arasındaki ikisi ortaktır); eski takım bitince yeniden 4 ve 8 |
| Üç AKA'lı yenileme (`max_nonce_reuse` = 0) | Hepsi 200; her birinde yeni SA takımı ve `port_pc`, aynı `port_ps`; gelen istek en yeni takımdan gitti |
| Nonce yeniden kullanımı (20) | `nc` 2 ve 3 ile iki yenileme 401'siz 200 aldı, SA aynı kaldı ve ömrü uzadı; `nc` yinelenince veya vektör süresi dolunca 401 ve yeni takım |
| Korumasız REGISTER, eski nonce | Kuralsız 200, `integrity-protected` kuralıyla 401 |
| Algoritma seçimi, gerçek telefon sıraları | Altı sıranın hepsinde `hmac-sha-1-96` / `null` ve kayıt tamam; yamasız derlemede test başarısız (6.2) |
| Security-Client'sız REGISTER | `ims.require_ipsec` 1: 421. 0: 401, 200, iki yönde istek; SA kurulmadı |
| İlk kayıtta Server-Name'siz UAA; yasaklı IMPU listede | I-CSCF S-CSCF'yi tablosundan seçti; P-Associated-URI yasaklıyı içermedi, ilk sırada `sip:+…` vardı |
| Yanıtsız iki 401'den sonra üçüncü ilk kayıt (240 s ömürle) | 200; gelen istek en yeni takımdan gitti |
| Bekletme, iki yönde re-INVITE | AAR'lar her iki oturumda güncellendi; aranan taraf bekletince etiketler ters, oturum düzeyindeki yön görünmedi (3.3) |
| P-CSCF 20 s durduruldu, bağ kapandı, süreç sürdü | Yeniden bağlandı; iki ASR'ye ASA 2001, iki uca BYE, iki STR. Bilinmeyen Session-Id'li ASR yanıtsız kaldı |
| SQN hatası, üç mesaj biçimi | Betikteki `auts` aramasıyla üçünde de MAR'da AUTS gönderildi; onsuz yalnızca `response` taşıyan biçimde |
| İki UE arasında arama | İki Rx oturumu, 183'ten önce iki AAR, BYE sonrası iki STR |
| Arama sırasında ASR | ASA 2001, iki yöne `Reason: SIP;cause=503` taşıyan BYE, STR (Termination-Cause 4 ve 1) |
| Yanıtlanmadan önce ASR; AAR reddi | A'ya 488, B'ye CANCEL |
| Yanıtsız bırakılan 401 (`pending_reg_expires` 30) ve süresi dolan kayıt | SA sayısı 30 s sonra ve kayıt süresinin sonundan 30 s sonra 0'a indi; o 30 s'de gelen REGISTER telefonu yeniden kaydetti |
| Havuzdan çok kayıt (8 SPI ve port çifti; bitiş yolu başına 16–40 tur) | On bir yolun hepsinde havuz tam geri geldi (2.5). `0002`, `0013` ve `0014` olmadan 10 turda kalan çift: sınamalı kayıt silme 10, reddedilen ilk kayıt 9, reddedilen yenileme 10, yanıtsız ilk kayıt ve yenileme 1'er; yenilemede 10 çift iki kez bırakıldı |
| Aralıksız kayıt ve kayıt silme, saniyede 50 tur | 3096 turda hata 0. `0002` ve `0013`–`0017` olmadan 1634 turda 3 kayıt tamamlanmadı, 8 doğru yanıt yeniden sınandı |
| 40 telefonun takımları dururken `kill -9` ve yeniden başlatma | 160 SA ve 320 politikanın hepsi silindi, yeni kayıtlar başarılı. `0013` olmadan 60 takımdan 26'sının SA'ları kaldı ve ilk 26 kayıt başarısız oldu |
| 4 port çifti, bol SPI | Kayıt silmeden art arda 12 yenileme ve baştan kayıt tamam: duran takımın portları verilmez. Yamasız: portlar baştan dönünce kayıt başarısız oldu |
| Korumalı porta ESP'siz mesaj, `net.sh`'ın kuralı yokken | 50 istek ve bir yanıt atıldı, HSS'e UAR gitmedi, telefonun kaydı ve takımı aynı (6.3). Yamasız: ESP'siz REGISTER kaydoldu, ardından gelen ESP'siz OPTIONS öteki telefona ulaştı |
| Üç CSCF'ye `kill -9`, iki telefon eski SA'larıyla baştan kaydolur | Üç turun hepsinde ilk deneme başarılı. `0018` olmadan aynı SPI yüzünden başarısız |
| Aramada korumasız baştan kayıt, sonra bekletme ve iki taraftan kapatma | Dördü de tamam, `port_ps` aynı. `0006` olmadan telefonun isteği çıkamadı, iki Rx oturumu açık kaldı |
| AKA'lı yenilemeden sonra susan telefona arama; eski takım çalarken biter (süreler kısaltılmış) | INVITE yeni takımdan, arama kuruldu. `0020` olmadan INVITE eskisinden gitti, 200 kayboldu |
| Kayıt silmenin 200'ü kaybolur, telefon 30 s sonra yineler | Aynı takımdan yine 200, HSS'e ikinci SAR gitmedi |
| Telefon NOTIFY'ı yanıtlamadan kaybolur, takımı biter; `net.sh`'ın kuralı yokken | Korumalı porttan ESP'siz paket 0. `0021` olmadan NOTIFY düz UDP ile yinelendi |
| Kayıt süresinin dolması, 8 çift, 3 × 7 takım | Havuz tam geri geldi |
| İki telefon aynı anda yeniler | Beş turun hepsi tamam. `0002` olmadan birinin 401'i ötekinin yeni takımını sildi, yenileme başarısız oldu |
| RTR | Tüm IMPU'larla RTA 2001 ve kayıt silindi; ardından yeni ilk kayıt başarılı |
| Yanıtlarda `ipsec_forward` hiç çağrılmadan; REGISTER'ın yanıtında `ipsec_create`'ten önce çağrılınca | İkisinde de üç AKA'lı yenileme ve arama UDP ve TCP'de tamam, ESP'siz paket 0: yanıtın yolunu `0005` belirler. Yamasız derlemede çağrı UDP'de zorunluydu, 401 ve SUBSCRIBE'ın 200'ü onsuz telefona ulaşmıyordu |
| 401 ile 200 arasında gelen istek; reddedilen yenileme | İkisi de eski takımdan. Yamasız: ikisi de yeni takımdan, o sırada eski takımdan gönderilen INVITE'ın 180'i eski takımdan |
| UDP ile INVITE | P-CSCF'nin 100'ü ve CANCEL'ın 200'ü `port_pc` → `port_us` ile ESP içinde ulaştı, telefon INVITE'ı yinelemedi. Yamasız: 100 üç koşuda ESP'siz çıktı, üçünde çekirdekte atıldı (`XfrmOutNoStates`) |
| İki `ims_client` arasında arama, UDP ve TCP; `sip.tolerate` boş | Kayıt, AKA'lı yenileme, ön koşullu arama, bekletme, arama sırasında yenileme, iki taraftan kapatma ve kayıt silme tamam; sapma olayı 0, RTP kaybı 0, iki uçta SA kalmadı. Yamasız: beş sapma `sip.tolerate`'teyken tamam; liste boşken aranan taraf INVITE'a yanıt gönderemedi, arama kurulmadı |

Betikteki yanıt kuralı: korumalı istek `ipsec_receive` ile karşılanır; takımı tanınmıyorsa istek yanıtsız atılır, tanınıyorsa bütün yanıtların yolu bu takıma bağlanır. REGISTER'ın yanıtı `onreply_route[REGISTER]`'dan, öteki isteklerinki `onreply_route[DIALOG]`'dan geçer; ikisi `ipsec_forward("pcscf_location", 0x183)`'ü de çağırır.

---

## 7. Çekirdekten beklenenler

Ayrıntı `core-network.md`'dedir; son sütun yerini gösterir.

| # | Beklenti | Kaynak | `core-network.md` |
|---|---|---|---|
| 1 | IMS VoPS = 1 yalnızca abonede `ims` var, IMS `up` ve UE'nin ses göstergesi `supported` ise; değilse 0. Acil servis bitleri 0 | [23.501 §5.16.3.2], [24.501 §9.11.3.5] | 2.5 |
| 2 | Saklı gösterge yoksa ilk kayıtta UE Radio Capability Check, 2.2'deki 2–4 sırası | [23.502 §4.2.8a], [38.413 §8.14.2] | 1.3 |
| 3 | `internet` ve `ims` eşzamanlı iki oturum; `ims`'te QFI 5 / 5QI 5, ses QFI 2 / 5QI 1 | [NG.114 §4.5] | 1.3, 2.6, 6.8 |
| 4 | PCO: 0x000C veya 0x0001 isteğine 0x000C ile P-CSCF IPv4 adresi; 0x0002 işaretlenir, 0x0012 saklanır | [24.501 §6.4.1.3], [24.229 §U.2.2.1] | 2.6 |
| 5 | IMS vektöründe AMF alanı `amf_field & 0x7FFF`; `usim` ve `isim` için ayrı SQN sayacı | [33.102 Ek H], [33.203 §8.1, §8.2] | 3.3 |
| 6 | IMPI; varsayılan önde, yasaklılar sonda sıralı IMPU'lar; bir IMPU'nun `sip:` veya `tel:` biçimiyle bulunması. S-CSCF adı bellektedir, veritabanında sütunu yoktur; MAR'da atanır, atanana kadar boştur (6.5) | [23.228 §E.3.1], [29.228 §6.1.1.1], 3.2 | 4.4, 5, 8.2 |
| 7 | DNN başına TUN ve havuz; aynı DNN'de UPF içi anahtarlama; IP havuzu FIFO | 1.3, 2.6 | 6.4, 6.5 |
| 8 | `ims` varsayılan UL ve DL PDR'si yalnızca P-CSCF adresini geçirir | [23.501 §5.7.1.5] | 6.4 |
| 9 | UL ses PDR'si N1N2 iletiminden önce, DL ses PDR'si gNB kabulünden sonra yazılır; arada DL ses varsayılan akıştan geçmez | [23.502 §4.3.3.2 adım 2a, 8a] | 1.3 |
| 10 | UPF: SDF MBR iki yönde, MFBR yalnızca DL'de | [23.501 §5.7.1.8] | 6.8 |
| 11 | Akış kaybını SMF N2'den öğrenir (`update_sm_context`), PCF'ye `rule_report` ile verir. Başarısız **değişiklik** kayıp değildir: eski kural etkin kalır | [23.502 §4.3.3.2], [29.512 §4.2.4.15] | 1.3, 8.2 |
| 12 | N2 bırakmada GBR akışı üç nedende korunur, diğerlerinde silinir (3.5) | [23.502 §4.2.6 adım 6a] | 7.4 |
| 13 | PCF kuralı 3.3'teki tablolarla ve `Codec-Data`'dan türetilir; SDP'nin sahibi etiketten değil porttan bulunur, yön SDP yanıtından alınır | [29.513 Tablo 7.2.3-1, 7.2.3-2, 7.3.3-1], 3.3 | 6.8 |
| 14 | `ims` oturumu veya 5G kaydı bitince: aramalara ASR, aboneye tüm IMPU'larla RTR. İkisini de SMF başlatır: 5G kaydı silinirken AMF her oturumu SMF'de bırakır | 2.6, [23.502 §4.2.2.3.2] | 7.4, 8.2 |
| 15 | IMS bağı kopunca AF oturumları, 5QI 1 akışları ve HSS işlevindeki kayıtlar silinir; PCF her AF oturumu için `session_terminated` bildirir, `dia` ASR'leri P-CSCF bağı dönünce gönderir. Üç bağ dönünce her açık `ims` oturumunda P-CSCF kurtarması. Dönem numarası yoktur | [23.380 §5.8.2.2, §5.8.2.4], 2.6 | 7.4 |
| 16 | `dia/` modülü ve anahtarları: `ims.diameter.address` 127.0.0.1, `ims.diameter.port` 3868, `ims.diameter.idle_s` 15, `ims.scscf_name` `sip:127.0.0.1:5062`, `ims.require_ipsec` `true`. Kamailio bu değerleri aynı dosyadan alır (6.3). Alan adı PLMN'den türetilir (2.1) ve eşin Origin-Realm'iyle karşılaştırılır | 6.5 | 7.5, 8.1 |
| 17 | `net.sh`: `esp4`, `xfrm_user`; `gstun1`'de ikinci adres `10.47.0.1/32` (yalnızca test sunucusu açıksa, 10.1); `gstun1` için NAT ve yönlendirme yok | 1.3, 10.1 | 6.7 |

---

## 8. Hücreden (RAN) beklenenler

Ayrıntı `ran-protocols.md`'dedir; son sütun karşılandığı yeri gösterir.

| # | Beklenti | Kaynak | `ran-protocols.md` |
|---|---|---|---|
| 1 | GBR akış kabulü, kabul denetimi, GFBR güvencesi; reddederken neden döndürme | [NG.114 §4.3.4], [38.413 §8.2.3] | 2.4.1 |
| 2 | 5QI 1 için ayrı RLC UM DRB; 5QI 5 için ayrı AM DRB | [NG.114 §4.3.1, §4.3.3] | 6.8.1, 6.8.2 |
| 3 | 5QI 5 DRB'sinde `discardTimer` = infinity | [NG.114 §4.3.1] | 6.8.2 |
| 4 | 5QI 1 ve 5QI 5 için radyo gecikme bütçesi 80 ms | [23.501 Tablo 5.7.4-1] | 2.4.1 |
| 5 | Arama sırasında DRB ekleme, değiştirme, silme; GBR akış kaybında Notify | [38.413 §8.2.3, §8.2.4], [23.228 §Y.2.4] | 6.8.3 |
| 6 | UE Radio Capability Check yanıtı | [38.413 §8.14.2] | 6.8.4 |
| 7 | ROHC 0x0001 ve 0x0002; C-DRX | [NG.114 §4.2, §4.3.2] | 4.6, 2.11 |
| 8 | GBR akışı sürerken eylemsizlik nedeniyle bağlantıyı bırakmama | Karar | 6.4 |
| 9 | CM-IDLE UE'ye gelen aramada paging ve hızlı dönüş | [23.502 §4.2.3.3] | 2.5 |

---

## 9. Modüller ve paralel geliştirme

```
src/core/pcf/          medya bilgisi → PCC kuralı, oturum bağlama, olaylar
src/core/udm/hss/      IMS kimlikleri, IMS vektörü, S-CSCF adı (bellekte), kayıt durumu
src/core/dia/          Diameter temel protokolü, Cx ve Rx sunucusu (6.5)
configs/kamailio/      CSCF betikleri, site.yaml, şablonlar (6.3)
scripts/ims/           build_kamailio.sh, gen_site.py, patches/ (6.2, 6.3)
scripts/host/systemd/  üç IMS birimi ve çekirdek eki (6.6)
tests/ims/             client/ (IPsec'li sahte UE), fake_diameter/, sipp/, alg_select/ (yama), cscf/ (6.7'deki deneyler)
```

İç arayüzler `core-network.md` 8.2'de tanımlıdır; `dia/` yalnızca şunları görür:

| Arayüz | Yön | Diameter karşılığı |
|---|---|---|
| `PolicyAuthorization` | `dia` → PCF | AAR → `create` / `update`, STR → `remove` |
| `AfEventSink` | PCF → `dia` | `allocation_failed` (yeni akış kurulamadı), `resources_lost`, `session_terminated` → ASR. `resources_allocated` ve `modification_failed` → mesaj yok; başarısız değişiklikte eski kural etkin kalır [29.512 §4.2.4.15] |
| `ImsSubscriberData` | `dia` → HSS işlevi | UAR → `authorize`, MAR → `auth_vector`, SAR → `assign_scscf`, LIR → `locate` |
| `ImsDeregistration` | SMF → `dia` | `ims` oturumu bitti (5G kaydının silinmesi dahil) → RTR |
| `ImsStateSink` | `dia` → AMF, SMF, PCF, HSS işlevi | Üç eşin bağ durumu |

SMF ile PCF arasındaki `SmPolicyControl` (SMF → PCF: oturum bağlama, akış raporu, oturum sonu) ve `SmPolicySink` (PCF → SMF: kural ekle, değiştir, sil) `dia`'dan bağımsızdır.

`ImsDeregistration`'ı yalnızca SMF çağırır: 5G kaydı UE, ağ veya zaman aşımıyla silinince AMF her PDU oturumunu SMF'de bırakır [23.502 §4.2.2.3.2, §4.2.2.3.3]. Bildirimler `core-network.md` 8.2'dedir.

`dia/` iki katmandır: `codec` (AVP ve mesaj, G/Ç yok) ve `server` (`epoll`, eş durum makinesi, oturum tablosu). İş kuralı içermez.

| Dalga | Paket | Önkoşul | Bitti ölçütü |
|---|---|---|---|
| 0 | Arayüzler, SQL şeması | `core-network.md` Dalga 0 | Derlenir, sahte gerçeklemeler var |
| 1 (paralel) | `pcf` | 0 | [29.513] Tablo 7.2.3-1, 7.2.3-2, 7.3.3-1 kurallarının tablo testi; girdi ve beklenen sonuç 3.3'teki örnek ve türevleridir, `tests/core/pcf/`'te C++ `AfSession` değerleri olarak yazılır |
| 1 (paralel) | `udm` HSS işlevi | 0 | IMS vektörü [35.208] setleriyle; AUTS yolu; 6.5'teki UAA tablosunun beş satırı |
| 1 (paralel) | `configs/kamailio/`, derleme betiği, yama, `gen_site.py`, birimler | 0, `libmnl-dev`, sahte UE ve sahte Rx/Cx ucu | 6.7'deki deneylerin tümü; yama sınaması (6.2) |
| 2 (paralel) | `dia` | `pcf`, `udm` HSS işlevi, Kamailio paketi | Gidiş-dönüş ve bozuk girdi (fuzz) testleri; Kamailio ile bütün komutlar; okunmayan M bitli AVP'ler (6.5) 5001 üretmez; 2.6'daki takılma deneyi |
| 2 (paralel) | SMF GBR akış ve modification | `core-network.md` Dalga 2 SMF | Sahte gNB ve UE ile kur/değiştir/sil |
| 2 (paralel) | AMF yetenek denetimi ve VoPS | AMF durum makinesi | Sahte gNB ile üç kayıt türü |
| 2 (paralel) | UPF içi anahtarlama, `gstun1` | UPF | İki sahte UE arasında RTP, gecikme ölçümü |
| 3 | Çekirdek + Kamailio | 1 ve 2 | Bölüm 10.1 |
| 4 | Telefon | RAN 5QI 1, Dalga 3 | Bölüm 10.2 |

Dalga 1 paketleri birbirine bağlı değildir ve eşzamanlı yürütülebilir. Paketlerin yazarları ve sırası `plan/work-packages.md`'dedir (K5, K7, K15, K16, K22, K23). RAN'daki VoNR işi (bölüm 8) `core-network.md` paketlerini beklemeden ilerler; ikisi Dalga 4'te birleşir.

---

## 10. Doğrulama

### 10.1 Telefonsuz

| Araç | Neyi doğrular | Neyi doğrulamaz | Kaynak |
|---|---|---|---|
| Sahte gNB ve UE (kendi kodumuz) | VoPS = 1 yolu (UE Radio Capability Check yanıtı), PCO, PDU oturumu değiştirme, GBR kuralları, IPsec dahil kayıt ve uçtan uca arama, P-CSCF kurtarması | Radyo | – |
| UERANSIM 3.4.0 | `ims` DNN'li ikinci PDU oturumu ve 5QI 5 akışı; SIP trafiğini UE TUN'undan geçirme | gNB'si UE Radio Capability Check Request ve PDU Session Resource Modify Request'i işlemez: VoPS **0 kalır**, ses akışı kurulamaz | [UERANSIM], `core-network.md` 9.3 |
| SIPp (Ubuntu 3.6.1; son sürüm 3.8.1) | `AKAv1-MD5` ile REGISTER, INVITE/PRACK/UPDATE senaryoları, RTP yankısı | IPsec | [SIPP] |
| `ip xfrm`, `tshark` | SA parametreleri, ESP, SIP, Diameter | – | – |

- Sahte UE ayrı ağ ad alanında çalışır (`core-network.md` 9.3); IPsec'i de XFRM ile kurar, böylece iki uç birbirinin SA'sını doğrular. VoPS = 1, ses akışı ve IPsec içeren ölçütler UERANSIM ile değil yalnızca onunla sınanır.
- **Test numarası.** İkinci telefon yoksa S-CSCF betiği, `site.inc`'teki test numarasını `sip:10.47.0.1:5070`'e yönlendirir; orada SIPp yanıtlar ve RTP'yi yankılar. Sunucu IMS'e kayıtlı değildir, IPsec gerekmez; telefonun sesi kendisine döner, codec çözülmez. `10.47.0.1/32`, `gstun1`'in ikinci adresidir: `ims` havuzunun (`10.46.0.0/16`) dışındadır, bu yüzden UPF onu UE sanmaz ve paketi TUN'a yazar. RTP yalnızca PCF'nin o arama için açtığı kuraldan geçer (1.3). Ölçüm: ad alanında TUN'a yazılan `10.46.0.10` → `10.47.0.1` UDP paketi sunucuya ulaştı, yanıtı TUN'dan okundu; `forward` zincirinin sayaçları 0 kaldı.

Ölçütler (Kamailio, `gstack-core`, sahte gNB ve UE birlikte):

| # | Ölçüt |
|---|---|
| 1 | Kayıt, `reg` aboneliği, iki sahte UE arasında arama; iki UE'de QFI 2 kurulur ve BYE'dan sonra silinir |
| 2 | Kayıt süresi 60 s'ye indirilmiş yapılandırmayla, `max_nonce_reuse` 0 ve 20 iken iki UE ile 200'er yenileme; `ip xfrm state` UE başına en çok 8 SA gösterir, süreç belleği artmaz |
| 3 | AUTS'un üç biçimi (2.3) SQN'yi eşitler |
| 4 | Sahte gNB akışı reddeder; arama sırasında `radio-connection-with-ue-lost`: arama iki uçta biter. `user-inactivity`: arama sürer |
| 5 | CSCF'lerin her birine `kill -9`: üç birim yeniden başlar, veri oturumu kesilmez; 0x0012 gönderen UE MODIFICATION COMMAND, göndermeyen UE #39 ile RELEASE COMMAND alır ve ikisi de yeniden kaydolur |
| 6 | `gstack-core`'a `kill -9`: IMS birimleri temiz başlar, UE yeniden kaydolur |
| 7 | `ims` oturumu kapanır: RTR'ye RTA 2001, sonraki kayıt başarılı |
| 8 | Süren aramada P-CSCF süreçleri 20 s `SIGSTOP`: bağ kapanır, devam edince arama iki uçta biter ve UE'ler yeniden kaydolur (2.6) |
| 9 | Süren aramanın akış değişikliği gNB'de reddedilir: ASR gönderilmez, arama sürer |
| 10 | `ims.require_ipsec` kapalı: Security-Client'sız UE kaydolur ve arar; açık: 421 alır |
| 11 | `core.yaml`'da `pcscf` ile `tun_address` farklı veya `site.yaml` bozuk: CSCF'ler başlamaz, veri oturumu çalışır, VoPS 0 |

### 10.2 Telefonla kabul

| # | Ölçüt |
|---|---|
| 1 | Telefon 5G'de kalır, `ims` oturumu açılır, ilk REGISTER'daki Security-Client kaydedilir ve ortak birleşim içerir; telefon IMS'e kaydolur (durum çubuğunda VoNR/VoLTE göstergesi veya servis menüsü) |
| 2 | Kayıt 24 saat boyunca korunur: en az 32 yenileme (2.5), AKA'lı olanlarda yeni SA takımı; SQN hatası sayısı 0. AKA'lı yenilemede `port_ps` ve `port_us` aynı kalır, `port_pc` ve `port_uc` değişir [33.203 §7.4.0]; telefon korumasız ilk kayda dönmez |
| 3 | Test numarasına ulusal biçimde (`0…`) arama: çalar, açılır, iki yönlü ses, kapatınca 5QI 1 akışı silinir |
| 4 | Telefon boşta iken gelen arama 50/50 ulaşır; 183'ten önceki paging süresi ölçülür |
| 5 | 60 dakikalık arama kesilmez; paket kaybı ≤ %1 (5QI 1 PER 10^-2) |
| 6 | Arama sırasında uçak kipi: ağ 5QI 1 akışını ve SIP oturumunu temizler |
| 7 | Aynı anda sesli arama ve `iperf3`; ses kaybı ölçüt 5'te kalır |
| 8 | CSCF süreçlerinden biri `kill -9` sonrası veri oturumu kesilmez, telefon yeniden kaydolur |

Ölçüt 1'de ortak birleşim yoksa telefon, 6.2'deki sürümle kaydolamaz; Security-Client hiç yoksa ölçüt `ims.require_ipsec` kapalı olarak yinelenir. Sonuç bölüm 11'e işlenir. Ölçütlerin süre ve tekrar sayıları tasarım seçimidir; ilk telefon ölçümünden sonra gözden geçirilir.

---

## 11. Açık noktalar

### Kapanan karar

I1 — IMS sunucusu Kamailio'dur, ayrı süreçlerde çalışır; Rx/Cx tarafını gStack yazar (bölüm 6).

### Kullanıcı kararı gerekenler

| # | Konu | Belgedeki varsayım |
|---|---|---|
| I2 | Sesli arama yapacak telefonun marka, model ve işletim sistemi sürümü? (`core-network.md` K3 ile aynı soru.) İkinci bir 5G SA telefon var mı? | Bir telefon; ikinci uç SIPp |
| I3 | SIM'de ISIM uygulaması var mı, ARA-M yazılabiliyor mu (kart modeli)? | sysmoISIM-SJA5 benzeri, ikisi de var |
| I4 | SMS istenecek mi? | İlk sürümde hayır |
| I5 | Acil arama (112) desteklenecek mi? | Hayır; ağ desteklediğini bildirmez |
| I6 | `libmnl-dev` sisteme kurulacak mı (Kamailio derlemesi; kurulum root ister, geliştirmede gerekmez: 6.2)? | Evet |

### Bilinen sapma

- Yanıtlanmamış aramada ASR gelince P-CSCF arayana 488 gönderir; standart 500 ister [24.229 §5.2.8.1.1]. Kod `ims_dialog`'da sabittir (`dlg_terminate`). İkisi de INVITE'ı bitiren son yanıttır. Aranana giden CANCEL'ın `Reason`'ı da bu yüzden 503 yerine 488 taşır [DENEY].

### Doğrulanamadı

- Doğrulanamadı: Kullanıcının telefonunun 001-01 PLMN'inde IMS ve VoNR'ı açtığı; telefon modeli bilinmiyor. Bölüm 5'teki aile gözlemleri tek projenin belgesindendir [DO5G-T].
- Doğrulanamadı: iPhone'un 001/01'de sesli arama yaptığı; Apple listesinde 001/01 yok, dayanak yalnızca [DO5G-T §12].
- Doğrulanamadı: Pixel, OnePlus ve iPhone'un Security-Client'ta ne sunduğu; yakalanmış kayıt bulunamadı (5.2).
- Doğrulanamadı: Telefonun yenilemede `nc`'yi artırdığı; standart yalnızca son yanıtın yeniden gönderilmesini söyler [24.229 §5.1.1.4.2]. Artırmayan telefonla her yenileme AKA'lı olur (2.5).
- Doğrulanamadı: Kamailio'nun Rx ile bir 5GC'ye bağlanıp telefonla VoNR araması yaptığı bir örnek; bulunan örnek N5 kullanır [DO5G-T §12]. Rx yolu bu makinede yalnızca test uçlarıyla ölçüldü (6.7).
- Doğrulanamadı: CoIMS'in VoNR'ı açtığı; belgesi yalnızca VoLTE ve VoWiFi'yi anar [COIMS].
- Doğrulanamadı: Üretici modeminin `vonr_enabled_bool` ile verilen VoNR komutuna uyduğu; Android kaynağı yalnızca komutun modeme verildiğini gösterir.
- Doğrulanamadı: Android'in "IMS kaydı yok" süresinin 180 s dışındaki modellerdeki değeri.
- Doğrulanamadı: UERANSIM'in UE tarafının PDU SESSION MODIFICATION COMMAND'a davranışı; kaynakta mesaj kodlanır, özellik listesinde yordam desteklenmez olarak geçer.
- Doğrulanamadı: `ims` oturumunun 64 paketlik tamponu, AMBR ve ARP değerleri için standart değer yok; tasarım seçimidir, ölçümle ayarlanır.
- Doğrulanamadı: Kullanıcı profili XML'inin şema dosyasıyla (`CxDataType_Rel11.xsd`) doğrulanması; dosya TS 29.228'e ek olarak verilir ve açılmadı. 6.5'teki XML, Ek E Tablo E.2'ye göre yazıldı ve benzeri Kamailio tarafından okundu [DENEY].

---

## 12. Kaynaklar

### 3GPP (ETSI yayını)

`https://www.etsi.org/deliver/` köküne göre:

| Kısaltma | Belge | Yol |
|---|---|---|
| [23.003] | TS 23.003 V17.11.0 | `core-network.md` bölüm 11 |
| [23.204] | TS 23.204 V17.0.0 | `etsi_ts/123200_123299/123204/17.00.00_60/ts_123204v170000p.pdf` |
| [23.228] | TS 23.228 V17.3.0 | `etsi_ts/123200_123299/123228/17.03.00_60/ts_123228v170300p.pdf` |
| [23.380] | TS 23.380 V17.3.0 | `etsi_ts/123300_123399/123380/17.03.00_60/ts_123380v170300p.pdf` |
| [23.501] | TS 23.501 V17.15.0 | `core-network.md` bölüm 11 |
| [23.502] | TS 23.502 V17.15.0 | `core-network.md` bölüm 11 |
| [23.503] | TS 23.503 V17.11.0 | `etsi_ts/123500_123599/123503/17.11.00_60/ts_123503v171100p.pdf` |
| [24.008] | TS 24.008 V17.9.0 | `core-network.md` bölüm 11 |
| [24.229] | TS 24.229 V17.19.0 | `etsi_ts/124200_124299/124229/17.19.00_60/ts_124229v171900p.pdf` |
| [24.341] | TS 24.341 V17.1.0 | `etsi_ts/124300_124399/124341/17.01.00_60/ts_124341v170100p.pdf` |
| [24.501] | TS 24.501 V17.18.1 | `core-network.md` bölüm 11 |
| [26.114] | TS 26.114 V17.9.0 | `etsi_ts/126100_126199/126114/17.09.00_60/ts_126114v170900p.pdf` |
| [29.214] | TS 29.214 V17.6.0 | `etsi_ts/129200_129299/129214/17.06.00_60/ts_129214v170600p.pdf` |
| [29.228] | TS 29.228 V17.1.0 | `etsi_ts/129200_129299/129228/17.01.00_60/ts_129228v170100p.pdf` |
| [29.229] | TS 29.229 V17.3.0 | `etsi_ts/129200_129299/129229/17.03.00_60/ts_129229v170300p.pdf` |
| [29.512] | TS 29.512 V17.18.0 | `core-network.md` bölüm 11 |
| [29.513] | TS 29.513 V17.14.0 | `etsi_ts/129500_129599/129513/17.14.00_60/ts_129513v171400p.pdf` |
| [29.514] | TS 29.514 V17.16.0 | `etsi_ts/129500_129599/129514/17.16.00_60/ts_129514v171600p.pdf` |
| [31.103] | TS 31.103 V17.0.0 | `etsi_ts/131100_131199/131103/17.00.00_60/ts_131103v170000p.pdf` |
| [33.102] | TS 33.102 V17.0.0 | `core-network.md` bölüm 11 |
| [33.203] | TS 33.203 V17.1.0 | `etsi_ts/133200_133299/133203/17.01.00_60/ts_133203v170100p.pdf` |
| [33.401] | TS 33.401 | `core-network.md` bölüm 11 |
| [35.208] | TS 35.208 | `core-network.md` bölüm 11 |
| [38.331] | TS 38.331 | `ran-protocols.md` bölüm 0 |
| [38.413] | TS 38.413 V17.15.0 | `core-network.md` bölüm 11 |

### IETF

`https://www.rfc-editor.org/rfc/rfc<numara>.txt`:

| Kısaltma | Konu |
|---|---|
| [RFC3261] | SIP |
| [RFC3262] | Güvenilir geçici yanıtlar, PRACK |
| [RFC3310] | HTTP Digest AKAv1 |
| [RFC3311] | UPDATE |
| [RFC3312], [RFC4032] | Ön koşullar ve güncellemesi |
| [RFC3329] | Güvenlik mekanizması anlaşması (sec-agree) |
| [RFC3556] | SDP `b=RS`, `b=RR` |
| [RFC3605] | SDP `a=rtcp` |
| [RFC3680] | `reg` olay paketi |
| [RFC3890] | SDP `b=TIAS`, `a=maxprate` |
| [RFC3966] | `tel` URI, `phone-context` |
| [RFC4028] | Oturum zamanlayıcıları |
| [RFC4169] | HTTP Digest AKAv2 |
| [RFC4303] | ESP |
| [RFC5761] | RTP ve RTCP'nin tek portta birleştirilmesi |
| [RFC6665] | SIP olay bildirimi |
| [RFC6733] | Diameter temel protokolü |

### Diğer

| Kısaltma | Kaynak |
|---|---|
| [NG.114] | GSMA NG.114 V11.0, 2026-09-22, https://www.gsma.com/newsroom/wp-content/uploads/NG.114-v11.0.pdf |
| [DENEY] | Bölüm 6.7 |
| [KAMAILIO] | https://github.com/kamailio/kamailio, dal `6.1`, commit `45d57b250b00c33aa430fafda6908da32beabe41`; karşılaştırma için dal `5.5`, etiket `6.1.6`, dal `master`. Paket deposu http://deb.kamailio.org |
| [FREEDIAMETER] | https://github.com/freeDiameter/freeDiameter, etiket 2.0.1: README, `SECURITY.md`, `doc/freediameter.conf.sample` |
| [SYSTEMD] | `systemd.unit(5)`, `systemd.exec(5)`, systemd 249 (Ubuntu 22.04) |
| [DO5G] | https://github.com/herlesupreeth/docker_open5gs, `ims_base/Dockerfile`, `pcscf/`, `icscf/`, `scscf/` yapılandırmaları |
| [KAMAILIO-I] | https://github.com/kamailio/kamailio/issues/5027 |
| [O5GS-I] | https://github.com/open5gs/open5gs/issues/ 337, 564, 3457 |
| [DO5G-I] | https://github.com/herlesupreeth/docker_open5gs/issues/ 43, 172, 458; https://github.com/herlesupreeth/Kamailio_IMS_Config/issues/35 |
| [OPENSIPS] | https://github.com/OpenSIPS/opensips (etiketler, 4.0 modül listesi), https://apt.opensips.org |
| [DO5G-T] | https://github.com/herlesupreeth/docker_open5gs, `TROUBLESHOOTING.md` |
| [COIMS] | https://github.com/herlesupreeth/CoIMS_Wiki |
| [ANDROID-CC] | https://developer.android.com/reference/android/telephony/CarrierConfigManager |
| [ANDROID-AOSP] | https://android.googlesource.com/platform/frameworks/base `telephony/java/android/telephony/CarrierConfigManager.java` (android-14.0.0_r1, 15.0.0_r1, 16.0.0_r1) ve `core/java/android/service/carrier/CarrierService.java`; `platform/packages/services/Telephony` `CarrierConfigLoader.java`; `platform/frameworks/opt/telephony` `GsmCdmaPhone.java` (android-14.0.0_r1) |
| [ANDROID-UICC] | https://source.android.com/docs/core/connect/uicc |
| [ANDROID-CARRIER] | https://source.android.com/docs/core/connect/carrier |
| [APPLE] | https://support.apple.com/guide/deployment/depac6747317/web |
| [SRSRAN-COTS] | `core-network.md` bölüm 11 |
| [SIPP] | https://sipp.readthedocs.io/en/latest/scenarios/sipauth.html, https://github.com/SIPp/sipp/blob/master/docs/media.rst |
| [UERANSIM] | https://github.com/aligungr/UERANSIM (README, wiki Feature-Set, `src/gnb/ngap/transport.cpp`) |
