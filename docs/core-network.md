# gStack 5G Çekirdek Ağ Tasarımı

Kapsam: AMF, SMF, UPF, AUSF, UDM (HSS işlevi dahil) ve PCF işlevlerini tek süreçte toplayan `gstack-core`. Standart tabanı 3GPP Release 17'dir. Köşeli parantez içindeki kısaltmalar (örn. `[24.501 §5.4.2]`) bölüm 11'deki kaynak tablosuna bakar. "Karar" ile başlayan satırlar gStack tasarım kararıdır; standart gereği değildir.

Bu belge şu alanları kapsamaz: gNB tarafı NGAP/GTP-U ve ASN.1 aracı seçimi (`ran-protocols.md`), thread/CPU ataması, derleme ve test altyapısı (`platform.md`), L1 (`phy.md`), CSCF'ler, SIP, IPsec ve medya (`ims.md`). IMS'in çekirdekteki karşılığı bu belgededir: `ims` PDU oturumu, ses için GBR akış, PCF, HSS işlevi, ses göstergesi (VoPS), paging. Çekirdek ağ iki hedef makinede de aynı kaynaktan derlenir (x86-64 dizüstü, aarch64 Jetson Orin NX); işlemciye özgü kod yalnızca ortak kütüphanededir (`platform.md` 5). "Bu makine" dizüstüdür; ölçümler ona aittir, Orin NX karşılıkları `orin-nx.md`'dedir.

---

## 0. Sistem sınırı

```
            N2: NGAP/SCTP (38412)      +-------------------- gstack-core --------------------+
 gNB  <------------------------------> |  AMF --- AUSF --- UDM + HSS --- SubscriberStore     |
  |                                    |   |                  |            (SQLite)           |
  |                                    |  SMF ------ PCF --- dia (Rx, Cx) <------------------|--- Kamailio
  |         N3: GTP-U/UDP (2152)       |   | N4 modeli (süreç içi)                           |    (P/I/S-CSCF)
  +----------------------------------> |  UPF --- gstun0 --- Linux IP / nftables --- N6      |         |
                                       |    \---- gstun1 (ims) -----------------------------|---------+
                                       +-----------------------------------------------------+
 UE   <--- N1: NAS (N2 içinde taşınır) ---> AMF / SMF
 UE   <--- Gm: SIP / IPsec ESP (`ims` oturumu içinde) ---> P-CSCF
```

| Arayüz | Uçlar | Protokol | Kaynak |
|---|---|---|---|
| N1 | UE–AMF | NAS (5GMM, 5GSM) | [23.501 §4.2.7], [24.501] |
| N2 | (R)AN–AMF | NGAP / SCTP; hedef port 38412, PPID 60 (big-endian) | [38.413], [38.412 §7] |
| N3 | (R)AN–UPF | GTP-U / UDP 2152; yerel adresler ayrı: UPF 127.0.0.1, gNB 127.0.0.2 (6.4) | [29.281 §4.4.2] |
| N6 | UPF–veri ağı | IP | [23.501 §4.2.7] |
| Rx ve Cx | PCF–P-CSCF; HSS–I/S-CSCF | Diameter / TCP 127.0.0.1:3868 [RFC6733]; kodlaması bizimdir (`src/core/dia`, `ims.md` 6.5). İç arayüzler N5 ve N70 servis anlamlarıyla kurulur (8.2). IMS sunucusu Kamailio'dur, ayrı süreçlerdir (`ims.md` 6) | [23.501 §4.4.3], [23.228 §Y.0, §AA.2.2.2] |

### 0.1 SBI (HTTP/2) ve N4 (PFCP) değerlendirmesi

| Bulgu | Kaynak |
|---|---|
| Kontrol düzlemi NF'leri birbirleriyle yalnızca servis tabanlı arayüzlerle konuşur; tek bir NF'nin içindeki NF servisleri arasındaki etkileşim standartta tanımlı değildir. | [23.501 §4.2.1, NOTE 1] |
| N4, SMF ile UPF arasındaki referans noktasıdır; protokolü PFCP'dir (UDP 8805). | [23.501 §4.2.7], [29.244] |
| UE ve gNB'nin gördüğü referans noktaları yalnızca N1, N2 ve N3'tür. | [23.501 §4.2.7] |

**Karar:** SBI ve PFCP kodlanmaz. Çekirdeğin tüm NF'leri gStack'indir; üçüncü taraf NF'lerle karışık çalışma kapsam dışıdır. Gerekçe:

1. NF'ler tek süreçtedir; aralarındaki mesajı dışarıdan gören bir uç yoktur. Telefon, gNB, UERANSIM ve PacketRusher davranışı bu arayüzlerden etkilenmez.
2. Kullanıcı düzlemi hızına katkıları yoktur; her yordama serileştirme, soket ve ek hata durumu eklerler.
3. İç arayüzler yine standart servis anlamlarıyla kurulur: AMF–SMF çağrıları `Nsmf_PDUSession` ve `Namf_Communication_N1N2MessageTransfer`, AMF–AUSF `Nausf_UEAuthentication`, AUSF–UDM `Nudm_UEAuthentication`, AMF/SMF–UDM `Nudm_SDM`/`Nudm_UECM` [23.502 §4.2.2.2.2, §4.2.3.3, §4.3.2.2.1; 33.501 §6.1.3], SMF–PCF `Npcf_SMPolicyControl` [23.502 §4.16.4, §4.16.5, §4.16.6], SMF–UPF ise PDR/FAR/QER/URR modeli [23.501 §5.8.2.11]. Böylece modül sınırları standart yordamlarla bire bir izlenir ve her modül tek başına test edilir.

---

## 1. NF işlevleri ve desteklenen yordamlar

### 1.1 NF işlevleri

[23.501 §6.2.1–6.2.3], bir NF'nin işlevlerinin bir kısmının veya tamamının tek örnekte desteklenmesine izin verir.

| NF | İlk sürümde | İlk sürümde yok | Kaynak |
|---|---|---|---|
| AMF (SEAF dahil) | N2 sonlandırma, N1 sonlandırma, NAS şifreleme/bütünlük, kayıt, bağlantı ve erişilebilirlik yönetimi, SM mesajı taşıma, kimlik doğrulama, 5G-GUTI atama, paging, UE Radio Capability Check, IMS VoPS göstergesi | Non-3GPP erişim, SMS, konum, handover, N26/EPS birlikte çalışma, dilim bazlı kimlik doğrulama | [23.501 §6.2.1] |
| SMF | Oturum kurma/değiştirme/bırakma, UE IP atama, UPF kurallarını yönetme, QoS parametreleri, DL veri bildirimi, PCF'den kural alma, GBR akış kurma/değiştirme/silme, akış kaybını PCF'ye bildirme, P-CSCF adresi verme ve P-CSCF kurtarması | Ücretlendirme, LADN, ATSSS, Ethernet/Unstructured | [23.501 §6.2.2] |
| UPF | PDU oturum çapası, paket yönlendirme, QFI işaretleme, Session-AMBR, MBR/MFBR, SDF süzgeci, aynı DNN'deki UE'ler arası anahtarlama, DL tamponlama ve bildirim, kullanım sayacı | UL CL / Branching Point, N9, DPI, reflective QoS | [23.501 §6.2.3] |
| UDM (ARPF, SIDF ve HSS işlevi dahil) | Kimlik doğrulama vektörü üretimi, SUCI çözme, abonelik verisi, sunan AMF/SMF kaydı; IMS kimlikleri, IMS vektörü, servis profili, IMS kayıt durumu (S-CSCF adı). SQN'nin tek sahibidir | UDR ayrımı, SMS yönetimi | [23.501 §6.2.7], [33.501 §6.12.5], [23.228 §Y.0] |
| AUSF | 5G-AKA | EAP-AKA' | [23.501 §6.2.8], [33.501 §6.1.3.2] |
| PCF | P-CSCF'den gelen medya bilgisini PCC kuralına çevirme, oturum bağlama, kaynak kaybını ve oturum sonunu bildirme | Varsayılan akışın QoS'u (abonelikten gelir), UE ve erişim politikası, ücretlendirme, 5QI 2 (görüntü) | [23.501 §6.2.4], [29.513 §6.2, §7.3.3] |

NRF, NSSF, NEF, SMSF, CHF bulunmaz. NSSF'nin yerini yapılandırmadaki sabit S-NSSAI listesi alır. CSCF'ler çekirdeğin parçası değildir, ayrı süreçte çalışır (`ims.md` 1.1).

### 1.2 İlk sürümün yordamları

| Yordam | 23.502 | NAS (24.501) | NGAP (38.413) |
|---|---|---|---|
| N2 kurulumu | §4.2.7.1 | – | §8.7.1 NG Setup, §8.7.2 RAN Configuration Update, §8.7.4 NG Reset, §8.7.5 Error Indication |
| Kayıt (initial, mobility, periodic) | §4.2.2.2.2 | §5.5.1.2, §5.5.1.3 | §8.6.1–8.6.3 NAS taşıma, §8.3.1 Initial Context Setup |
| Kimlik doğrulama ve güvenlik | §4.2.2.2.2 | §5.4.1.3, §5.4.2, §5.4.3 | §8.6.2, §8.6.3 |
| UE'nin kaydı silmesi | §4.2.2.3.2 | §5.5.2.2 | §8.3.3 UE Context Release |
| Ağın kaydı silmesi | §4.2.2.3.3 | §5.5.2.3 | §8.3.3 |
| UE'nin başlattığı servis isteği | §4.2.3.2 | §5.6.1 | §8.3.1, §8.2.1 |
| Ağın başlattığı servis isteği, paging; tetik: DL verisi (`internet`, `ims`), N1/N2 SM iletimi veya yeniden kayıt isteği (2.5) | §4.2.3.3 | §5.6.2 | §8.5.1 Paging, §8.2.1 |
| AN bırakma | §4.2.6 | – | §8.3.2 UE Context Release Request, §8.3.3 |
| UE yapılandırma güncelleme (GUTI, yeniden kayıt isteği) | §4.2.4.2 | §5.4.4 | §8.6.2, §8.6.3, §8.3.3 |
| PDU oturumu kurma | §4.3.2.2.1 | §6.4.1 | §8.2.1 PDU Session Resource Setup |
| PDU oturumu değiştirme (ağdan): GBR akış ekleme, GFBR/MFBR değiştirme, akış silme | §4.3.3.2 | §6.3.2 | §8.2.3 PDU Session Resource Modify |
| QoS akışını veya oturumun kaynaklarını gNB'nin bırakması, GFBR bildirimi | §4.3.3.2 (adım 1e), §4.3.4.2 (adım 1d) | §6.3.2 | §8.2.4 PDU Session Resource Notify |
| PDU oturumu bırakma | §4.3.4.2 | §6.3.3, §6.4.3 | §8.2.2 |
| Kullanıcı düzlemini kapatma/açma | §4.3.7, §4.2.3.2 | §5.6.1 | §8.2.2, §8.2.1 |
| UE radyo yeteneğini saklama | – ([23.501 §5.4.4.1]) | – | §8.14.1 UE Radio Capability Info Indication, §8.3.1 |
| Ses yeteneği denetimi | §4.2.8a | – | §8.14.2 UE Radio Capability Check |
| AS anahtarını yenileme (CM-CONNECTED'da yeni AKA sonrası) | – ([33.501 §6.9.4.4]) | §5.4.2 | §8.3.4 UE Context Modification |
| NAS iletilemedi | – | §5.4.x abnormal cases | §8.6.4 NAS Non Delivery Indication |

**Karar:** SERVICE ACCEPT her zaman PDU session status taşır; AMF eşitlemeyi kendisi başlatabilir [24.501 §5.6.1.4.1]. SMF'nin tek başına bitirdiği oturumu UE böyle öğrenir.

Xn/N2 handover (§4.9.1.2, §4.9.1.3) tek hücre olduğu için ilk sürümde yoktur. NGAP dağıtıcısı desteklemediği yordamı yordam kritikliğine göre işler [38.413 §9.4.3, §10.3.4.1]: `reject` olanlara (HANDOVER REQUIRED, HANDOVER CANCEL, PATH SWITCH REQUEST, UPLINK RAN EARLY STATUS TRANSFER) `Error Indication` ile yanıt verir, `ignore` olanları (HANDOVER NOTIFY, UPLINK RAN STATUS TRANSFER) yanıtsız yok sayar. Overload Start/Stop (§8.7.7, §8.7.8) gönderilmez (karar): ölçülen tek aşırı yük `max_ues`'tir, dolunca fazla bağlantı bırakılır (7.4). IMS ve GBR için kullanılan dört yordam (§8.2.3, §8.2.4, §8.5.1, §8.14.2) gNB tarafında `ran-protocols.md` 7.2 ve 6.8'de aynı kapsamla vardır.

### 1.3 Ana akışlar

**Kayıt (SUCI ile, ilk açılış):**

| # | Yön | Mesaj | İşlem |
|---|---|---|---|
| 1 | gNB→AMF | Initial UE Message (REGISTRATION REQUEST) | AMF UE NGAP ID ayrılır; `User Location` ve `RRC Establishment Cause` saklanır |
| 2 | iç | AUSF/UDM | SUCI çözülür, SQN ilerletilip kalıcı yazılır, vektör üretilir |
| 3 | AMF→UE | AUTHENTICATION REQUEST (ngKSI, ABBA, RAND, AUTN) | T3560 başlar |
| 4 | UE→AMF | AUTHENTICATION RESPONSE (RES*) | HRES* = HXRES* kontrolü (SEAF), ardından RES* = XRES* (AUSF); SUPI ve K_SEAF ancak bundan sonra AMF'ye verilir [33.501 §6.1.3.2.0] |
| 5 | AMF→UE | SECURITY MODE COMMAND | T3560; bölüm 2.4 |
| 6 | UE→AMF | SECURITY MODE COMPLETE (NAS message container) | Kapsayıcıdaki tam REGISTRATION REQUEST işlenir [24.501 §4.4.6]; `blocked` ve dilim denetimi burada yapılır (2.5) |
| 7 | AMF→gNB | Initial Context Setup Request (K_gNB, UE Security Capabilities, GUAMI, Allowed NSSAI, NAS: REGISTRATION ACCEPT) | T3550 başlar. K_gNB, son SECURITY MODE COMPLETE'in UL NAS COUNT değeriyle türetilir [33.501 §6.8.1.2.2] |
| 8 | gNB→AMF | UE Radio Capability Info Indication | Yetenek ham oktet dizisi olarak UE bağlamında saklanır, öncekinin yerine geçer [38.413 §8.14.1] |
| 9 | UE→AMF | REGISTRATION COMPLETE | T3550 durur, yeni 5G-GUTI geçerli olur |

8 ile 9'un sırası değişebilir; AMF ikisini birbirinden bağımsız işler.

**Karar:** Initial Context Setup her kayıtta çalıştırılır; böylece AS güvenliği PDU oturumundan önce kurulur.

**IMS abonesinde ses göstergesi.** AMF, VoPS bitini gNB'nin bildirdiği ses göstergesine göre verebilir [23.501 §5.16.3.2]; gösterge için gereken UE yeteneği ise AS güvenliği kurulduktan sonra alınır (`ran-protocols.md` 6.3). Bu yüzden abonede IMS etkinse (4.4) ve UE bağlamında ses göstergesi yoksa 7–8. adımların yerine şu sıra çalışır:

| # | Yön | Mesaj | İşlem |
|---|---|---|---|
| 7a | AMF→gNB | Initial Context Setup Request, NAS-PDU'suz | NAS-PDU bu mesajda isteğe bağlıdır [38.413 §9.2.2.1]; K_gNB aynı kuralla türetilir |
| 7b | gNB→AMF | UE Radio Capability Info Indication, Initial Context Setup Response | Yetenek saklanır |
| 7c | AMF→gNB | UE Radio Capability Check Request | Saklı yetenek eklenir; yoksa gNB UE'den alır [23.502 §4.2.8a] |
| 7d | gNB→AMF | UE Radio Capability Check Response | `IMS Voice Support Indicator` saklanır [38.413 §8.14.2] |
| 7e | AMF→UE | Downlink NAS Transport (REGISTRATION ACCEPT) | VoPS biti 2.5'teki koşulla; T3550 başlar |

**Karar:** 7c'ye `timers.voice_check_s` (2 s) içinde yanıt gelmezse gösterge `not supported` sayılır, `error` loglanır, saklanmaz ve kayıt sürer. 7a'nın yanıtı için ayrı süre yoktur: 7a'dan 15 s (UE'nin T3510'u, [24.501 Tablo 10.2.1]) sonra REGISTRATION ACCEPT hâlâ gönderilmediyse UE kaydı bırakmıştır ve AMF bağlantıyı bırakır. Gösterge saklıysa kayıt yukarıdaki 7. adımla, REGISTRATION ACCEPT Initial Context Setup içinde olarak tamamlanır.

**UE radyo yeteneği** [23.501 §5.4.4.1]:

| Olay | AMF davranışı |
|---|---|
| Sonraki her Initial Context Setup Request | Saklanan yetenek gönderilir; gNB telefona yeniden sormaz |
| Yetenek yok | IE gönderilmez; gNB yeteneği UE'den alıp 8.14.1 ile yükler |
| Initial registration, RM-DEREGISTERED'a geçiş | Saklanan yetenek silinir |
| "UE Radio Capability Update" içeren mobility registration | Saklanan yetenek silinir |
| Ses göstergesi | Yetenekle birlikte saklanır ve silinir. Denetimden sonra yetenek ilk kez yüklenirse korunur; saklı olandan farklı bir yetenek yüklenirse silinir ve sonraki kayıtta yeniden sorulur |
| `UE Radio Capability for Paging` geldiyse | Saklanır, PAGING mesajına eklenir [38.413 §8.14.1, §9.2.4.1] |

**PDU oturumu kurma:** UL NAS TRANSPORT (PDU session ID, request type, S-NSSAI, DNN, 5GSM kapsayıcı) → SMF: abonelik kontrolü, IP ve TEID ayırma, UPF oturumu (UL PDR etkin, DL FAR=buffer) → PDU Session Resource Setup Request (N3 UL TNL bilgisi, PDU session type, QoS flow listesi, Session-AMBR, Security Indication, UE-AMBR, NAS: PDU SESSION ESTABLISHMENT ACCEPT) → yanıttaki gNB TEID/adresi ile DL FAR=forward. `PDU Session Aggregate Maximum Bit Rate`, non-GBR akış kurulurken zorunludur [38.413 §9.3.4.1].

- **Security Indication:** SMF, UP güvenlik politikasını oturum kurulurken her zaman verir [33.501 §6.6.1]. Politika aboneden, orada yoksa (DNN, S-NSSAI) yapılandırmasından alınır ve oturum boyunca değişmez [23.501 §5.10.3]. `required` ve `not needed` değerlerini gNB değiştiremez; `required` karşılanamazsa gNB oturum kaynaklarını reddeder ve SMF oturumu kurmaz [33.501 §6.6.1]. Bütünlük `required` veya `preferred` ise `Maximum Integrity Protected Data Rate Uplink` da gönderilir [38.413 §9.3.1.27]; değeri UE'nin PDU SESSION ESTABLISHMENT REQUEST'te bildirdiğidir. **Karar:** varsayılan gizlilik `required`, bütünlük `not needed`.
- **UE-AMBR:** AMF daha önce göndermediyse PDU Session Resource Setup Request'te gönderir [38.413 §8.2.1.2]. Kayıttaki Initial Context Setup oturum içermediği için ilk gönderim ilk oturum kurulumundadır; oturum listesi taşıyan Initial Context Setup'ta (servis isteği) IE zorunludur [38.413 §9.2.2.1].
- **İki oturum:** IMS'li telefonda `internet` ve `ims` oturumları aynı anda açıktır. Her birinin TEID'i, UE IP'si, Session-AMBR'si, UP güvenlik politikası ve kuralları ayrıdır; aynı QFI iki oturumda ayrı akıştır. UE-AMBR iki oturumun non-GBR toplamına uygulanır [23.501 §5.7.2.6]. `ims` DNN'inin UP güvenlik politikası `internet` ile aynıdır.

**Ses akışı (ağdan PDU oturumu değiştirme)** [23.502 §4.3.3.2]. Ses için akışı ağ kurar ve arama bitince siler; bir IMS oturumundaki tüm sesler tek 5QI 1 akışındadır [NG.114 §4.5.2], [23.228 §Y.2.3.1].

| # | Kurma | Silme |
|---|---|---|
| 1 | PCF kuralı SMF'ye verir: 5QI 1, ARP 2, RTP ve RTCP süzgeçleri, GBR, MBR, kapı durumu | PCF kuralı siler |
| 2 | SMF kuralı 5QI ve ARP'si aynı akışa bağlar, yoksa QFI 2'yi açar [29.513 §6.4]. GFBR = akıştaki kuralların GBR toplamı, MFBR = MBR toplamı [23.503 §6.2.2.4] | Akışta başka kural kalmadıysa akış silinir; kaldıysa GFBR/MFBR yeniden hesaplanır ve "değiştirme" yapılır |
| 3 | UPF'ye UL PDR'si yazılır, QFI 2'den gelen paket kabul edilir (adım 2a). DL ses PDR'si henüz yoktur; bu arada gelen DL ses paketi atılır (6.4) | UPF'de DL ses PDR'si silinir |
| 4 | UE CM-IDLE ise paging (6.4). PDU Session Resource Modify Request: `QoS Flow Add or Modify Request List` (`GBR QoS Flow Information` ile) ve NAS PDU SESSION MODIFICATION COMMAND; T3591 başlar | `QoS Flow to Release List` ve NAS komutu; T3591 başlar |
| 5 | Modify Response akışı kabul ederse DL ses PDR'si QFI 2 ile yazılır (adım 8) | Modify Response |
| 6 | PDU SESSION MODIFICATION COMPLETE: T3591 durur, PCF'ye `SUCCESSFUL_RESOURCES_ALLOCATION` | COMPLETE: UL PDR'si silinir, QFI ve QoS kuralı kimliği boşa çıkar |

- GBR akışta `GBR QoS Flow Information` zorunludur; yoksa gNB akışı başarısız sayar [38.413 §8.2.3.4]. ARP'nin öncelik, ön alma yetkisi ve ön alınabilirlik alanlarının üçü de zorunludur [38.413 §9.3.1.19]. **Karar:** değiştirmede QFI'nin tüm QoS parametreleri gönderilir; gNB eskisinin tamamını değiştirir (`ran-protocols.md` 6.8.3).
- gNB akışı reddederse (`radio-resources-not-available`) mesajda başarılı istek kalmadığı için NAS komutu UE'ye iletilmez [38.413 §8.2.3.2]. SMF T3591'i durdurur, yordamı iptal eder [24.501 §6.3.2.5 e] ve PCF'ye `FAILED_RESOURCES_ALLOCATION` bildirir; yeni akışın UL PDR'si silinir.
- UE komutu MODIFICATION COMMAND REJECT ile reddederse [24.501 §6.3.2.4] yeni akış gNB ve UPF'den kaldırılır ve `FAILED_RESOURCES_ALLOCATION` bildirilir.
- **Süren aramada değişiklik başarısız olursa** (GFBR/MFBR veya süzgeç; gNB reddi, UE reddi ya da T3591'in 5. dolması) eski PCC kuralı değişmeden etkin kalır ve arama sürer; SMF değişikliğin başarısızlığını PCF'ye bildirir [29.512 §4.2.4.15], olay kural durumu "etkin" ile kaydedilir [29.514 §4.2.5.8]. P-CSCF'ye mesaj gitmez: Rx'te karşılığı RAR'dır ve Kamailio RAR'ı yanıtlamaz (`ims.md` 6.4), ASR ise aramayı bitirirdi. **Karar:**
  - UPF'de değişiklik boyunca eski ve yeni PDR'ler birlikte durur, MBR ve MFBR ikisinin büyüğüdür; COMPLETE gelince eskiler, başarısızlıkta yeniler silinir.
  - gNB reddettiyse eski yapılandırması zaten geçerlidir (`ran-protocols.md` 6.8.3). gNB kabul edip UE reddettiyse veya yanıt vermediyse SMF, NAS'sız bir Modify Request ile gNB'yi eski GFBR/MFBR'ye döndürür.
  - T3591 dolduysa UE'nin komutu uygulayıp uygulamadığı bilinmez; QoS kuralı ve akış tanımı "UE ile eşitlenecek" işaretlenir [24.501 §6.3.2.5 a] ve sonraki değiştirmede veya UE bağlanınca yeniden gönderilir.
- `ims` oturumunun kullanıcı düzlemi kapalıyken gelen kuralda gNB'de oturum yoktur; akış Modify ile değil, kullanıcı düzlemini açan PDU Session Resource Setup'ın akış listesinde kurulur; N2 SM bilgisi QFI'leri, QoS profillerini ve N3 tünel bilgisini birlikte taşır [23.502 §4.2.3.3].
- Yordam sürerken gelen UE istekleri: RELEASE REQUEST yordamı iptal eder, MODIFICATION REQUEST yok sayılır [24.501 §6.3.2.5 c, d]. Aynı oturumun yeni PCC değişikliği SMF'de sıraya girer.
- Yordam sürerken AMF aynı oturumun kullanıcı düzlemini yeniden kurmayı isterse (UE yeni bağlantıdan SERVICE REQUEST gönderdi) SMF T3591'i durdurur, değiştirmeyi iptal eder ve kullanıcı düzlemini değişiklikten önceki akışlarla kurar [24.501 §6.3.2.5 g]. **Karar:** kurulum bitince değiştirme baştan yürütülür (maddenin notu buna izin verir); PCF'ye başarısızlık bildirilmez.
- `Notification Control` istenmez: PCC kuralında istenmedikçe SMF bunu açamaz ve amacı, hızını uyarlayabilen uygulamadır [23.501 §5.7.2.4.1]. gNB'nin bıraktığı akış bundan bağımsız olarak §8.2.4 ile gelir (7.4).

---

## 2. NAS (TS 24.501)

### 2.1 Mesaj kapsamı

Kod değerleri [24.501 Tablo 9.7.1 ve 9.7.2], içerik tabloları [24.501 §8.2, §8.3].

- 5GMM: Registration request/accept/complete/reject, Deregistration request/accept (iki yön), Service request/accept/reject, Configuration update command/complete, Authentication request/response/reject/failure, Identity request/response, Security mode command/complete/reject, 5GMM status, UL/DL NAS transport.
- 5GSM: PDU session establishment request/accept/reject, modification request/reject/command/complete/command reject, release request/reject/command/complete, 5GSM status.

### 2.2 Kodlama yaklaşımı

**Karar:** NAS, ASN.1 değildir; elle yazılan, tablo güdümlü bir codec kullanılır.

- Her mesaj için `constexpr` IE tablosu: `{IEI, format, min, max, zorunluluk, codec fonksiyonu}`. Tablolar [24.501 §8.2.x/8.3.x] tablolarıyla satır satır eşleşir. Yeni IE eklemek bir satır ve bir IE codec'idir.
- Formatlar: V, LV, T, TV, TLV, LV-E, TLV-E [24.501 §9.11.1].
- Giriş `std::span<const uint8_t>`; çözülen mesaj, değişken uzunluklu IE'ler için girişe görünüm (view) tutar. Mesaj işlenirken heap ayrılmaz. Bağlamda saklanacak alanlar açıkça kopyalanır.
- Bilinmeyen IEI atlama [24.007 §11.2.4]: bit 8 = 1 ise IE 1 oktettir; bit 8 = 0 ve bit 7–5 = 1 ise (0x70–0x7F) TLV-E, 2 oktet uzunluk; diğerleri TLV, 1 oktet uzunluk.
- Kod çözücü ve kodlayıcı saf fonksiyondur; durum, zamanlayıcı veya kripto bilmez.
- Güvenlik başlığı (`Security header type`, MAC, SQN; [24.501 §9.3, §8.2.28]) codec'in dışında, `nas_security` katmanında işlenir.

Hata sınıfları doğrudan [24.501 §7] davranışına eşlenir:

| Codec sonucu | AMF/SMF davranışı | Madde |
|---|---|---|
| `TooShort` (mesaj tipi okunamıyor) | Mesaj yok sayılır | §7.2.1 |
| `PtiReserved` (255) | Mesaj yok sayılır | §7.3.1 d; [24.007 §11.2.3.1a] |
| `PtiUnassigned` (0): establishment, modification veya release REQUEST | 5GSM STATUS #81 | §7.3.1 c |
| `PtiMismatch`: MODIFICATION COMPLETE, RELEASE COMPLETE veya MODIFICATION COMMAND REJECT'te kullanımda olmayan PTI | 5GSM STATUS #47 | §7.3.1 a |
| `InvalidPduSessionId`: 5GSM başlığında PDU session ID 0 veya 15'ten büyük | MODIFICATION REQUEST'te MODIFICATION REJECT #43, RELEASE REQUEST'te RELEASE REJECT #43; diğer mesajlar yok sayılır | §7.3.2 a, b, d |
| `UnknownMessageType` | STATUS #97 | §7.4 |
| `MandatoryIeError` | STATUS #96; PDU session ESTABLISHMENT, MODIFICATION ve RELEASE REQUEST'te ilgili REJECT, #96 | §7.5.1, §7.5.3 |
| `ComprehensionRequired`: bilinmeyen veya sırası bozuk IE, "comprehension required" kodlu | `MandatoryIeError` ile aynı | §7.5.1, §7.5.3 |
| `UnknownOptionalIe`, `OutOfSequence` ("comprehension required" değil), `RepeatedIe` | Yok say; tekrarda ilk IE geçerli | §7.6 |
| `OptionalIeSyntaxError` | IE yok sayılır | §7.7.1 |
| `ConditionalIeError` | Mesaj yok sayılır, STATUS #100 | §7.7.2 |
| `SemanticError` | Yordama özgü; tanım yoksa yok say | §7.8 |
| MODIFICATION REQUEST'te Requested QoS rules veya QoS flow descriptions içeriği hatalı: `operation_error`, `filter_error` | MODIFICATION REJECT; `operation_error`'da #84, `filter_error`'da #45. IE "yok" sayılmaz | §6.4.2.4.1; sınıflama §6.3.2.4 b, d |

Geçerli ama oturumu olmayan PDU session ID'de SMF aynı iki REJECT'i #43 ile verir [24.501 §6.4.2.6 b, §6.4.3.6 a]. UL NAS TRANSPORT'un PDU session ID IE'sindeki geçersiz kimlikte (0 veya 15'ten büyük) AMF, DL NAS TRANSPORT #90 gönderir [24.501 §7.3.2 c].

QoS içeriğinde iki hata türü birden varsa standart ağ için sıra yazmaz; **karar:** önce #84.

"Comprehension required" kodlaması: TLV'de IEI bit 8–5 = 0 (0x00–0x0F); TLV-E'de 0x7E ve 0x7F [24.007 §11.2.5]. §7.5.1 ağa mesajı yine de işleme seçeneği tanır; **karar:** mesaj işlenmez, #96 döner.

### 2.3 Durum makineleri

AMF, UE başına ağ tarafı 5GMM durumları [24.501 §5.1.3.2.3]: `DEREGISTERED`, `COMMON_PROCEDURE_INITIATED`, `REGISTERED`, `DEREGISTERED_INITIATED`. Buna dik olarak CM durumu: `IDLE` / `CONNECTED` [23.501 §5.3.3].

SMF, PDU oturumu başına ağ tarafı 5GSM durumları [24.501 §6.1.3.3]: `INACTIVE`, `ACTIVE`, `INACTIVE_PENDING`, `MODIFICATION_PENDING`; ayrıca PTI başına `PROCEDURE_TRANSACTION_INACTIVE/PENDING`. Koddaki `establishing`, standardın `ACTIVE` durumunun ilk evresidir: ACCEPT yoldadır ve gNB oturumu hâlâ reddedebilir [24.501 §6.1.3.3.3, §6.4.1.7 e].

**Karar:** Durum makineleri açık geçiş tablosuyla yazılır (`durum × olay → eylem, yeni durum`). Tabloda bulunmayan çift derleme zamanında değil testte yakalanır: birim testi tüm çiftleri dolaşır ve tanımsız çiftte başarısız olur.

### 2.4 Kimlik doğrulama ve Security Mode

| Kural | Kaynak |
|---|---|
| ABBA uzunluğu 2, değeri 0x0000 | [33.501 §A.7.1] |
| Yeni ngKSI, UE'nin bildirdiği ngKSI'dan farklı seçilir; #71 (ngKSI already in use) alınırsa yeni ngKSI ile tekrar | [24.501 §5.4.1.3] |
| #20 (MAC failure), #26 (non-5G authentication unacceptable): **karar:** ilkinde Identity Request ile SUCI alınır ve SUCI ile yeni kimlik doğrulama yapılır; aynı yordamda ikincisinde AUTHENTICATION REJECT (telefondaki etkisi: 2.5). GUTI–SUPI eşlemesi karşılaştırılmaz: AMF, SUCI'nin hangi SUPI'ye ait olduğunu doğrulama bitmeden öğrenemez [33.501 §6.1.3.2.0]; eşleme yanlışsa SUCI ile yapılan doğrulama zaten başarılı olur. Standart kimlik istemeyi ve sonlandırmayı ağa bırakır | [24.501 §5.4.1.3.7 c, d] |
| #21 (synch failure): eski bağlam bırakılır, AUTS ve ilgili RAND ile UDM'de yeniden eşzamanlama, yeni vektör. **Karar:** art arda ikincisinde REGISTRATION REJECT #9 | [33.501 §6.1.3.3.2], [33.102 §6.3.5], [24.501 §5.4.1.3.7 f] |
| Kimlik doğrulama sürerken UE farklı bir REGISTRATION REQUEST gönderirse yeni sınama başlar ve ilk sınamanın yoldaki yanıtı yok sayılır. AUTHENTICATION RESPONSE, eski RAND ve HXRES* ile tanınır. AUTHENTICATION FAILURE hangi sınamaya ait olduğunu söylemez: eski sınamanın gönderildiği sayıda FAILURE yok sayılır; son sınamanınsa UE, T3560 dolup sınama yinelenince yeniden gönderir | Karar; yeni kayıt [24.501 §5.5.1.2.8 e] |
| RES* yanlış ve UE 5G-GUTI kullandıysa: SUCI iste, yeniden doğrula; SUCI kullandıysa AUTHENTICATION REJECT | [24.501 §5.4.1.3.5] |
| SMC: bütünlük korumalı, şifresiz, başlık tipi "integrity protected with new 5G NAS security context", UE güvenlik yetenekleri aynen geri gönderilir | [24.501 §5.4.2.2] |
| AKA ile oluşan yeni bağlam kullanıma alınırken **DL ve UL NAS COUNT birlikte sıfırlanır**: DL, SMC gönderilirken; UL, SMC ile bağlam UE'de etkinleşince. SECURITY MODE COMPLETE'ten başlayarak UL NAS COUNT 0'dan sayılır | [24.501 §5.4.2.2, §5.4.2.3] |
| REGISTRATION REQUEST bütünlük kontrolünden geçmediyse (MAC'siz gelen dahil) veya kapsayıcısı çözülemediyse SMC'de RINMR biti ile tam mesaj istenir; UE'nin SECURITY MODE COMPLETE'te yinelediği istek işlenir | [24.501 §4.4.4.3, §5.4.2.2] |
| Bütünlük korumalı REGISTRATION REQUEST veya SERVICE REQUEST'te NAS message container varsa: MAC doğrulanır, kapsayıcının değeri geçerli bağlamla ve dıştaki mesajın UL NAS COUNT'uyla çözülür (`decipher_container`, 8.2) ve **içindeki mesaj** yordamı başlatan ilk mesaj sayılır; dıştaki mesaj yalnızca açık IE'leri taşır | [24.501 §4.4.6], [33.501 §6.4.6] |
| UE, bağlamı yokken yalnızca açık IE'lerle REGISTRATION REQUEST gönderir; tam mesaj SECURITY MODE COMPLETE içindeki kapsayıcıdan alınır | [24.501 §4.4.6] |
| DEREGISTRATION REQUEST ilk mesaj olduğunda şifresiz gelir | [24.501 §4.4.6] |
| Güvenli alışveriş kurulduktan sonra bütünlüğü doğrulanmayan mesaj atılır | [24.501 §4.4.4.3] |
| 5G-GUTI, korumalı mesajın içindedir; bağlam ancak mesaj okununca bulunur. Başlık önce bağlamsız açılır (`open_unverified`, 8.2), bağlam bulununca aynı mesaj `unprotect` ile doğrulanır. Bağlam yoksa yalnızca aşağıda sayılan mesajlar kabul edilir | [24.501 §4.4.4.3, §4.4.6] |
| Zamanlayıcı dolunca yeniden gönderilen DL mesajı yeniden kurulur ve yeni NAS COUNT ile korunur | [24.501 §4.4.3.1] |

Bütünlük koruması olmadan kabul edilen mesajlar: REGISTRATION REQUEST, IDENTITY RESPONSE (istenen kimlik SUCI ise), AUTHENTICATION RESPONSE, AUTHENTICATION FAILURE, SECURITY MODE REJECT, DEREGISTRATION REQUEST, DEREGISTRATION ACCEPT; SERVICE REQUEST'te kontrol başarısızsa bağlam değiştirilmeden SERVICE REJECT #9 gönderilir [24.501 §4.4.4.3]. **Karar:** Bağlantının UE'si ilk mesajının MAC'iyle doğrulanmışsa, güvenli alışveriş kurulmadan gelen doğrulanmamış DEREGISTRATION REQUEST, SERVICE REQUEST ve çözülemeyen mesaj yok sayılır. Doğrulanmamış REGISTRATION REQUEST, reddedilecekse (sunulmayan kayıt türü, ortak güvenlik algoritması yok) yine yok sayılır: ret bu bağlantıda bütünlük korumalı gider ve #9 alan UE 5G-GUTI'sini ve ngKSI'sını siler [24.501 §5.5.1.3.5]. Değilse yeni kimlik doğrulama başlatır. Doğrulama veritabanı hatası gibi bir nedenle sürdürülemezse bağlantı ret gönderilmeden bırakılır. Başarılıysa SMC'deki RINMR ile UE kendi isteğini yineler ve yalnızca o işlenir; yinelemezse bağlantı bırakılır. UE kendini kanıtlayana kadar 5GMM bağlamı, kaydı ve oturumları değişmez, kanıtladıktan sonra da başkasının isteği işlenmez.

NAS COUNT: 16 bit taşma sayacı + 8 bit SQN = 24 bit, algoritmaya 32 bite tamamlanarak verilir [24.501 §4.4.3.1]. BEARER girişi 3GPP erişimi için NAS bağlantı kimliği 0x01'dir [33.501 §6.4.2.2, §6.4.3.1]. Sayaç taşmasına yaklaşınca yeni AKA başlatılır; DL sayacı yine de biterse AMF bağlantıyı bırakır ve güvenlik bağlamını siler, UE sonraki bağlantısında yeniden doğrulanır [24.501 §4.4.3.5].

### 2.5 Kayıt kabulü ve reddi

REGISTRATION ACCEPT içeriği: 5GS registration result, yeni 5G-GUTI, TAI list, Allowed NSSAI, 5GS network feature support, PDU session status (UE gönderdiyse), Negotiated DRX parameters (UE istediyse), T3512 value [24.501 §5.5.1.2.4, Tablo 8.2.7.1.1].

- 5G-GUTI: initial ve mobility kayıtta her zaman, paging'e yanıt veren servis isteğinden sonra her zaman yenilenir; periodic kayıtta da yenilenir. 5G-TMSI öngörülemez üretilir [33.501 §6.12.3]. **Karar:** 5G-TMSI, `RAND_bytes` ile üretilen 32 bittir; kullanımda olan değer atılır.
- **DRX:** UE'nin `Requested DRX parameters` değeri aynen kabul edilir, bağlamda saklanır ve PAGING'de `Paging DRX` olarak gNB'ye verilir [24.501 §5.5.1.2.4], [38.413 §8.5.1.2]; paging döngüsü hücrenin değeri ile bunun küçüğüdür (`ran-protocols.md` 2.5).
- **IMS VoPS:** `IMS-VoPS-3GPP` = 1, aşağıdakilerin hepsi sağlanırsa; değilse 0 [23.501 §5.16.3.2], [24.501 §9.11.3.5]. Acil servis bitleri her zaman 0'dır.

| Koşul | Kaynağı |
|---|---|
| `ims.enabled` | Yapılandırma (7.5) |
| Abonede IMS kaydı ve `ims` oturumu var | Veritabanı (4.4) |
| IMS durumu `up` | Üç CSCF'nin de Diameter bağı kurulu (`dia`, 8.2) |
| UE'nin ses göstergesi `supported` | UE Radio Capability Check (1.3) |

**Karar:** Bir CSCF'nin bağı kopunca durum hemen değil, `ims.down_hold_s` (30 s) dolunca `down` olur. Sebep: bit 0 alan "voice centric" UE N1 modunu kapatıp hücreden ayrılır [24.501 §4.9.2]; bit 1 iken ise UE, IMS kaydı için üreticinin belirlediği süre kadar bekler [24.501 §4.3.2]. CSCF'lerin birkaç saniyelik yeniden başlaması telefonu hücreden düşürmemelidir. Bit yalnızca kayıtta verilir, CONFIGURATION UPDATE COMMAND'da yoktur [24.501 §8.2.19]; durum `down`'dan `up`'a dönünce AMF, bu sürede 0 almış IMS abonelerine "registration requested" göstergeli CONFIGURATION UPDATE COMMAND gönderir [24.501 §5.4.4.2]. Komutta başka parametre yoktur, onay istenir. Boştaki abone önce paging ile bağlanır (karar; standart beklemeye de izin verir [23.502 §4.2.4.2], ama telefon periyodik kayda kadar sessiz kalırdı). COMPLETE gelince AMF N1 bağlantısını bırakır [24.501 §5.4.4.4]; UE, bağlantı bırakıldıktan sonra mobility kaydı başlatır [24.501 §5.4.4.3] ve bit 1 alır. Paging'e yanıt vermeyen telefon biti sonraki kaydında alır. COMPLETE'ten önce bağlantı koparsa yordam iptal edilir [24.501 §5.4.4.6 b 2 i] ve UE yeniden çağrılır. **Karar:** en çok 3 bağlantı denenir, komut gönderilmemiş olsa da sayılır; sonra gösterge bir sonraki kayda kalır. Paging ile gelen UE'ye önce yeni 5G-GUTI, onayından sonra bu komut gider [33.501 §6.12.3].

Reddin telefon üzerindeki etkisi (yanlış seçilirse telefon test sırasında hücreye bir daha gelmez). #3, #6, #7, #11, #12, #13, #15 ve #62 satırları **bütünlük korumalı** ret içindir; korumasız ret aşağıda ayrı tablodadır.

| Neden | UE'de sonuç | gStack kullanımı |
|---|---|---|
| #3, #6, #7 ve bütünlük korumalı AUTHENTICATION REJECT | USIM, telefon kapatılana veya SIM çıkarılana kadar 5GS için geçersiz | #3 yalnızca abone kaydı `blocked` ise ve yalnızca SMC'den sonra; #6, #7 kullanılmaz |
| #11 | PLMN yasaklı listeye girer | Kullanılmaz |
| #12, #13, #15 | TAI yasaklı listeye girer | Kullanılmaz |
| #9, #10 (mobility/periodic registration ve servis isteğinde) | UE yeni initial registration başlatır; #9'da 5G-GUTI, TAI list ve ngKSI'yı siler, #10'da 5G-GUTI'sini ve tam yerel güvenlik bağlamını korur | Servis isteğinde: 5G-S-TMSI bilinmiyor ya da MAC doğrulanmıyorsa korumasız #9 [24.501 §4.4.4.3]; UE doğrulanmış ama kaydı silinmişse korumalı #10; kayıtta 7.4 |
| #9 (initial registration'da) | Listelenen nedenler dışında olduğundan UE bunu olağandışı durum sayar. Deneme sayacı 5'ten küçükken T3511 (10 s) sonra yeniden dener. Sayaç 5 olunca 5G-GUTI, TAI list ve ngKSI silinir, T3502 (12 dk) başlar, UE PLMN aramasına geçebilir; tek kayıt modundaki UE E-UTRA seçmeye çalışır ve N1 modunu kapatabilir [24.501 §5.5.1.2.7] | SUPI veritabanında yok, SUCI çözülemedi |
| #22 | T3346 süresince bekleme. Ret bütünlük korumalı değilse UE gönderilen süreyi kullanmaz, 15–30 dk arası rastgele bekler [24.008 Tablo 11.3a, not 7] | Aşırı yük, veritabanı hatası; yalnızca bütünlük korumalı ve her zaman T3346 ile (2.7) |
| #96, #100 | UE olağandışı durum sayar; #96'da deneme sayacını 5 yapması önerilir [24.501 §5.5.1.2.7 d] | Çözülemeyen REGISTRATION REQUEST: zorunlu IE hatasında #96, koşullu IE hatasında #100 [24.501 §5.5.1.2.8 b, §5.5.1.3.8 b] |
| #62 | Dilim yok | İstenen ve varsayılan S-NSSAI abonelikte yok; yalnızca SMC'den sonra |

Kaynak: [24.501 §5.5.1.2.5, §5.5.1.3.5, §5.6.1.5, §5.4.1.3.5, §10.2]. **Karar:** SUPI veritabanında yoksa veya SUCI çözülemezse #3 değil #9 döner ve olay `warn` seviyesinde loglanır; #9, USIM'i geçersiz kılmaz ve TAI'yi yasaklamaz. Kayıt beşinci denemeden önce düzeltilirse telefon bir sonraki T3511'de bağlanır. Beşinci başarısız denemeden sonra kendiliğinden dönüş garanti değildir: UE LTE'ye geçmiş veya N1 modunu kapatmış olabilir. N1 modu, UE PLMN seçimi yaptığında yeniden açılır [24.501 §4.9.2]; test yordamında bunun için telefon kapatılıp açılır.

**Bütünlük korumasız ret** (güvenli NAS alışverişi kurulmadan önce):

| Mesaj | UE'de sonuç | Kaynak |
|---|---|---|
| REGISTRATION/SERVICE REJECT #3, #6, #7, #11, #12, #13, #15, #27, #31, #62, #72, #73 | T3247, 30–60 dk arası rastgele değerle başlar | [24.501 §5.3.20.2] |
| Bunlardan #3, #6, #7 | Ayrıca 5G-GUTI ve ngKSI silinir, "SIM/USIM considered invalid for GPRS services" sayacı 1 artar, bulunulan TAI "5GS forbidden tracking areas for roaming" listesine girer, UE başka TA'da hücre arar | [24.501 §5.3.20.2] |
| AUTHENTICATION REJECT (T3516 veya T3520 çalışırken) | T3247 ve #3 ile aynı işlem | [24.501 §5.4.1.3.5] |
| Sayaç UE'ye özgü üst değerdeyse (en çok 10) | USIM, telefon kapatılana veya SIM çıkarılana kadar geçersiz | [24.501 §5.3.20.2, §5.4.1.3.5] |
| T3247 dolunca | Bu yolla eklenen TAI'ler listeden çıkar; sayaç üst değerin altındaysa USIM yeniden geçerli olur ve UE gerekirse kayıt başlatır | [24.501 §5.3.20.2] |

Sayaç kalıcı bellektedir, SIM çıkarılınca sıfırlanır [24.501 §5.3.20.2]. Yasaklı TAI listesi telefon kapatılınca da silinir [24.501 §5.3.13].

Sonuç: SIM ile veritabanındaki K/OPc uyuşmazsa akış `MAC failure` → AUTHENTICATION REJECT olur ve tek TAI'li hücremiz telefon için 30–60 dk yasaklanır. **Karar:**

- SMC tamamlanmadan yalnızca #9, #96, #100 ve gerektiğinde AUTHENTICATION REJECT gönderilir; #3 ve #62 SMC'den sonra, bütünlük korumalı gönderilir.
- #22 bütünlük korumasız gönderilmez. Güvenlik kurulmadan çıkan veritabanı veya iç hatada, bağlantı sınırı (`max_ues`, 7.5) dolduğunda ve kapanışta AMF ret göndermeden bağlantıyı bırakır: UE bunu olağandışı durum sayar ve T3511 (10 s) sonra yeniden dener [24.501 §5.5.1.2.7 e, Tablo 10.2.1].
- SUCI ile gelen UE'de `MAC failure`, "K/OPc/AMF alanı uyuşmuyor" açıklaması ve SUPI ile `error` seviyesinde loglanır. Logu AUSF yazar (`abandon`, neden `mac_failure`; 8.2): AMF bu anda SUPI'yi bilmez.
- Test yordamı (9.4): anahtar düzeltildikten sonra telefon kapatılıp açılır; T3247 beklenmez. Bu yolla art arda ret alan SIM çıkarılıp takılarak sayaç sıfırlanır.

### 2.6 PDU oturumu

PDU SESSION ESTABLISHMENT ACCEPT zorunlu alanları: seçilen tip, SSC mode, Authorized QoS rules, Session-AMBR [24.501 Tablo 8.3.2.1.1]. Ayrıca PDU address, S-NSSAI, DNN, Authorized QoS flow descriptions, Extended PCO eklenir. QoS flow descriptions, QFI 5QI'ye eşit değilse zorunludur [24.501 §6.4.1.3]; gStack her zaman gönderir.

| Akış | QFI | 5QI | NAS'ta akış tanımı | QoS kuralı |
|---|---|---|---|---|
| `internet` varsayılan | 1 | 9 | 5QI | Varsayılan; tümünü eşleştirir, öncelik değeri 255 |
| `ims` varsayılan | 5 | 5 | 5QI | Varsayılan; tümünü eşleştirir, 255. SIP bu akıştadır [NG.114 §4.5.1.1] |
| `ims` ses | 2 | 1 | 5QI, GFBR UL/DL, MFBR UL/DL; GBR akışta dördü de zorunludur [24.501 §6.4.1.3, §9.11.4.12] | Varsayılan değil; RTP ve RTCP için birer kural, `rtcp-mux`'ta tek kural. Süzgeç UL yönlüdür: karşı ucun IPv4 adresi, UDP, karşı uç portu; kaynak port kullanılmaz, çünkü SDP yalnızca alış portunu bildirir [29.513 Tablo 7.2.3-2]. Öncelik 10'dan başlar ve oturumda tekildir |

Tümünü eşleştiren süzgeç yalnızca varsayılan kuralda olabilir ve o kural en yüksek öncelik değerini alır [24.501 §6.2.5.1.1.2]. Ses kuralı, varsayılan kuraldan önce değerlendirilen daha küçük bir değer alır [24.501 §9.11.4.13]. UE farklı bir sayı bildirmedikçe SMF oturum başına 16 süzgeç varsayar [24.501 §6.4.1.3]; bir ses araması en çok 2 süzgeç kullanır.

| İstek | Yanıt |
|---|---|
| IPv4 | Kabul |
| IPv4v6 | IPv4 kabul, 5GSM cause #50 |
| IPv6 | Reject #50 |
| Ethernet, Unstructured | Reject #28 |
| SSC mode 2/3 | Reject #68; Allowed SSC mode IE = SSC mode 1 |
| Bilinmeyen DNN | Reject #27; dilimde yoksa #70 |
| Always-on istendi | "not allowed" göstergesi eklenir |
| IP havuzu bitti | Reject #26 |
| Request type "existing PDU session" | Reject #54: taşınacak oturum yoktur, tek erişim vardır ve EPS yoktur [24.501 §6.4.1.7 d] |
| Abone verisi okunamadı veya UPF oturumu iç hatayla kurulamadı | Reject #38 |
| Bütünlük politikası `required`, UE'nin bildirdiği hız UL veya DL'de "NULL" | Reject #82 [24.501 §6.4.1.4.1, Tablo 9.11.4.7.2] |
| UE'den PDU SESSION MODIFICATION REQUEST | MODIFICATION REJECT #32: oturumu yalnızca ağ değiştirir (1.2). İstenen kuralların içeriği hatalıysa #84 veya #45 (2.2) |

Kaynak: [24.501 §6.4.1.3, §6.4.1.4]. DNN gönderilmezse abonedeki varsayılan DNN kullanılır. Tablo `ims` için de aynıdır: UE, IPv6 isteğine #50 alınca IPv4 ile yeniden ister [NG.114 §4.9]. `ims.enabled` kapalıysa veya abonede `ims` oturumu yoksa `ims` DNN'i bilinmeyen DNN'dir.

**Back-off timer:** #27 ve #70 reddinde Back-off timer value IE yoksa UE, SIM/ME'de SM Retry Timer yapılandırılmamışsa aynı DNN'i (#70'te aynı DNN + S-NSSAI'yi) 12 dk boyunca istemez [24.501 §6.4.1.4.3]; kayıt düzeltilse de telefon bekler. **Karar:** IE her zaman açıkça gönderilir:

| Neden | Değer | Gerekçe |
|---|---|---|
| #27, #70 | 30 s | Düzeltilen DNN'e dönüş gecikmesi 30 s'yi aşmaz; 0 gönderilse UE hemen yeniden deneyebilir ve ret döngüsü oluşabilir |
| #26 (T3396) | 60 s | Boşalan adres için bekleme [24.501 §6.4.1.4.2] |
| #38, #82 | 30 s | IE yoksa #38'de bekleme süresini UE seçer [24.501 §6.2.12]; 30 s, hata veya politika düzelince dönüşü sınırlar |
| #28, #50, #54, #68 | Gönderilmez | Bu nedenlerde IE tanımlı değildir [24.501 §8.3.3.2] |
| #32 (MODIFICATION REJECT) | Gönderilmez | UE isteği SM Retry Timer, yoksa 12 dk boyunca yinelemez [24.501 §6.4.2.4.3 a]; ağ bu isteği hiç kabul etmez |

Kodlama GPRS timer 3: bit 8–6 birim (`011` = 2 s, `100` = 30 s, `101` = 1 dk), bit 5–1 değer [24.008 Tablo 10.5.163a]. Değerler `sm.backoff_s` ile değiştirilir (7.5).

Extended PCO [24.008 Tablo 10.5.154]:

| UE'den gelen | Yanıt |
|---|---|
| 0x000D (DNS IPv4) | DNS adresi |
| 0x0010 (IPv4 Link MTU) | `ue_mtu` |
| 0x000C veya 0x0001 (P-CSCF IPv4, IPv6 isteği), IMS DNN'inde | 0x000C = `dnns[].pcscf`. UE ikisinden birini istediğinde SMF P-CSCF adresi vermek zorundadır [24.501 §6.4.1.3]; IPv6 adresi verilmez |
| 0x000C veya 0x0001, diğer DNN'lerde | Yanıtsız |
| 0x0002 (IM CN Subsystem Signalling Flag) | Oturum IMS sinyalleşmesi olarak işaretlenir. Geri gönderilmez; UE bu göstergeyi ağdan alınca yok sayar [24.229 §U.2.2.1A] |
| 0x0012 (P-CSCF Re-selection support) | Saklanır; P-CSCF kurtarma yolunu belirler (7.4) |
| 0x0003 (DNS IPv6) | Yanıtsız |

### 2.7 Zamanlayıcılar

Yeniden gönderim: ilk 4 zaman aşımında tekrar, 5.'de yordam iptal [24.501 §5.4.1.3.7, §5.4.2, §6.3.3.5]. Değerler [24.501 Tablo 10.2.2 ve 10.3.2].

| Zamanlayıcı | Değer | Yordam |
|---|---|---|
| T3513 | Ağa bağlı; **karar:** 4 s, 3 deneme | Paging |
| T3522 | 6 s | Ağın başlattığı deregistration |
| T3550 | 6 s | Registration accept |
| T3555 | 6 s | Configuration update |
| T3560 | 6 s | Authentication, SMC |
| T3570 | 6 s | Identity |
| T3346 | **Karar:** 40 s + UE başına rastgele en çok 20 s, 2 s adımla (11 değer); UE'ye bildirilir | #22'den sonra bekleme [24.501 §5.3.9] |
| T3512 | Varsayılan 50 dk (3000 s, kodu 0x05); UE'ye bildirilir | Periyodik kayıt |
| Mobile reachable | T3512 + 4 dk; varsayılan 54 dk | UE erişilemez işaretleme |
| Implicit deregistration | T3512 + 4 dk; varsayılan 54 dk | Bağlam silme |
| T3591 | 16 s | PDU session modification (ses akışı dahil) |
| T3592 | 16 s | PDU session release |

**Karar:** T3346, yapılandırılan süreye yarısına kadar rastgele pay eklenerek verilir; UE'ler aynı anda dönmesin [24.501 §5.3.9]. Yapılandırmada 2–40 s dışı reddedilir: GPRS timer 62 s'ye kadar 2 s, sonra 1 dk adımlıdır [24.008 Tablo 10.5.172], daha uzun sürede dağılım kaybolurdu.

**Karar:** T3512 varsayılanı 50 dk'dır. Standardın varsayılanı olan 54 dk [24.501 Tablo 10.2.1] GPRS timer 3 ile kodlanamaz: değer en çok 31 birimdir, 1 dk'lık birimden sonraki 10 dk'dır [24.008 Tablo 10.5.163a]. Yapılandırılan süre, onu aşmayan en büyük kodlanabilir değere iner; mobile reachable ve implicit deregistration süreleri yapılandırılandan değil kodlanan değerden hesaplanır. `timers.t3512_s` < 2 yapılandırmada reddedilir: 0 kodlanırsa UE periyodik kayıt yapmaz [24.501 §5.3.7].

Mobile reachable ve implicit deregistration: [24.501 §5.3.7]. Tüm değerler yapılandırma dosyasından değiştirilebilir. **Karar:** Tek `timerfd` üzerinde hiyerarşik zamanlayıcı çarkı; UE başına işletim sistemi zamanlayıcısı açılmaz.

---

## 3. Güvenlik

### 3.1 Kimlik doğrulama algoritmaları

| Algoritma | Tanım | Doğrulama verisi | gStack |
|---|---|---|---|
| MILENAGE (f1, f1*, f2, f3, f4, f5, f5*) | [35.205], [35.206 §4.1] | [35.207], [35.208 §4.3.1–4.3.20] (20 set) | Zorunlu |
| TUAK (K 128/256 bit, Keccak yineleme sayısı ayarlanabilir) | [35.231 §5, §6] | [35.232], [35.233] (6'şar set) | Zorunlu |

**Karar:** İkisi de `AkaAlgorithm` arayüzünü uygular; algoritma abone kaydındadır. TUAK'ta 3GPP uyumu için MAC 64, CK/IK 128 bit, RES 32–128 bit alınır [35.231 §7.2].

TUAK çekirdeği Keccak-f[1600]'dür. OpenSSL'in SHAKE256'sı yalnızca tek yinelemeye karşılık gelir; yineleme sayısı > 1 olan SIM profilleri için Keccak-f[1600] permütasyonu tarafımızca yazılır ve [35.232 §5] ile doğrulanır.

### 3.2 Anahtar türetme ağacı

KDF: HMAC-SHA-256(Key, S), `S = FC || P0 || L0 || P1 || L1 ...`, Li 16 bit [33.220 §B.2.0].

```
K, OPc/TOPc ──f3,f4──> CK, IK
CK||IK ──FC 0x6A (SNN, SQN⊕AK)──────────> K_AUSF        [33.501 Ek A.2]
CK||IK ──FC 0x6B (SNN, RAND, RES)───────> RES*/XRES*    (düşük 128 bit) [A.4]
SHA-256(RAND || XRES*) ─────────────────> HXRES*        (düşük 128 bit) [A.5]
K_AUSF ──FC 0x6C (SNN)──────────────────> K_SEAF        [A.6]
K_SEAF ──FC 0x6D (IMSI rakamları, ABBA)─> K_AMF         [A.7]
K_AMF  ──FC 0x69 (0x01, alg)────────────> K_NASenc      (düşük 128 bit) [A.8]
K_AMF  ──FC 0x69 (0x02, alg)────────────> K_NASint      (düşük 128 bit) [A.8]
K_AMF  ──FC 0x6E (UL NAS COUNT, 0x01)───> K_gNB         [A.9]
K_AMF  ──FC 0x6F (K_gNB veya NH)────────> NH            [A.10]; handover yok, türetilmez
```

- SNN = `5G:mnc<3 hane>.mcc<3 hane>.3gppnetwork.org`; 2 haneli MNC başına 0 eklenir [24.501 §9.12.1].
- AUTN'deki AMF alanında ayırma biti (bit 0) 1 olmalıdır [33.501 §6.1.3.2.0]; varsayılan `8000` [33.102 Ek H].
- K_gNB, NAS SMC çalıştıysa son SECURITY MODE COMPLETE'in, çalışmadıysa CM-IDLE→CONNECTED geçişini başlatan NAS mesajının UL NAS COUNT değeriyle türetilir [33.501 §6.8.1.2.2, §6.9.4.4].
- `K_AMF` türetmesinin P0'ı SUPI IMSI ise yalnızca IMSI rakamlarıdır [33.501 §A.7.0].
- K_AUSF, K_SEAF türetilince silinir; onu kullanan SoR, UPU ve AKMA sunulmaz.

### 3.3 SQN yönetimi

| Kural | Kaynak |
|---|---|
| SQN = SEQ \|\| IND, 48 bit | [33.102 Ek C.1.1.1] |
| Zamana bağlı olmayan şema, IND 5 bit, dizi 32, Δ = 2^28 | [33.102 §C.3.2] |
| Her vektörde SEQ artar, IND döngüsel ilerler | [33.102 §C.3.4] |
| AUTS: SQN_MS ⊕ AK* çözülür. SQN_HE'den üretilecek sonraki SQN'yi USIM kabul edecekse SQN_HE değişmez. Etmeyecekse MAC-S doğrulanır ve yalnızca doğruysa SQN_HE = SQN_MS yazılır. Sonra yeni vektör üretilir | [33.102 §6.3.5 adım 1–6] |
| "Kabul edecek" koşulu (karar): SEQ_MS < SEQ_sonraki ≤ SEQ_MS + Δ. SEQ_MS dizideki en büyük değer olduğundan bu, her IND için yeterlidir. Sayaç böylece gecikmiş veya yinelenmiş bir AUTS ile geri alınmaz | [33.102 §C.2.1, §C.2.2] |
| USIM ile IMS'e giren UE'de anahtar ve SQN denetimi 5GS ile ortaktır; ISIM'in anahtarı ve SQN denetimi ayrı olabilir | [33.203 §8.1, §8.2] |
| IMS vektöründe AMF alanının ayırma biti 0'dır: bit 1 olan vektörün CK ve IK'sı HSS'ten çıkamaz, IMS'te ise P-CSCF'ye gider | [33.401 §6.1.2], [33.203 §6.1.0] |

**Karar (iki sayaç):** `usim` (`subscriber.sqn`) 5G-AKA ve ISIM'siz IMS-AKA için, `isim` (`ims_identity.isim_sqn`) ayrı anahtarlı ISIM için. İki sayacı da yalnızca UDM ilerletir; IMS sunucusu SQN tutmaz, AUTS'u UDM'ye iletir. 5G ve IMS vektörleri iç içe istense bile IND her vektörde ilerlediği için USIM'in 32'lik dizisinde farklı yerlere düşer ve birbirini geçersiz kılmaz [33.102 §C.1.2, §C.3.4], [33.203 Ek G]. IMS vektörünün AMF alanı `amf_field & 0x7FFF`'tir (varsayılan `8000` için `0000`); bit 8–15 karta özgü olabileceği için korunur [33.102 Ek H].

**Karar:** Yeni SQN, vektör AUSF'ye veya IMS sunucusuna verilmeden önce veritabanına kalıcı yazılır. Aksi durumda çekirdek yeniden başlayınca eski SQN kullanılır ve telefon `synch failure` döndürür. Kalıcı yazmanın süresi bu makinede p50 1,16 ms, p99 1,57 ms, en yüksek 4,00 ms ölçüldü (1000 `UPDATE` işlemi, WAL + `synchronous=FULL`, ext4/NVMe; `python3 -I b.py t.db`, `sqlite3` modülü 3.37.2). T3560'ın 6 s'si yanında ihmal edilebilir; bu yüzden yazma kontrol thread'inde senkrondur. Süreçler arası yazma kilidi (bölüm 5) buna 1,2 µs ekler; kilitle birlikte `write_sqn` 1,45 ms ortalama (`dev`, CPU 10; `core_udm_store_bench`, `tests/core/udm_store`). Kilit başkasındaysa çekirdek en çok 1 s bekler, sonra vektör üretilmez (7.4, veritabanı yazma hatası).

### 3.4 NAS algoritmaları

AMF'nin desteklemesi zorunlu olanlar: NEA0, 128-NEA1, 128-NEA2, NIA0, 128-NIA1, 128-NIA2; NEA3/NIA3 isteğe bağlı [33.501 §5.5.1, §5.5.2]. UE için de aynı küme zorunludur [33.501 §5.2.2, §5.2.3].

| Algoritma | Temel | Uygulama |
|---|---|---|
| 128-NEA2 / NIA2 | AES-128-CTR / AES-128-CMAC | gStack yazar (`/src/common/crypto`); PDCP ile aynı kod (`ran-protocols.md` 4.4) |
| 128-NEA1 / NIA1 | SNOW 3G | gStack yazar; OpenSSL 3.0.2'de yok |
| 128-NEA3 / NIA3 | ZUC | İlk sürümde yok |

Giriş düzenleri [33.401 Ek B.1.3, B.2.2, B.2.3]; SNOW 3G tanımı [SNOW3G].

**Karar:** Varsayılan öncelik: bütünlük NIA2 > NIA1, şifreleme NEA2 > NEA1 > NEA0. Seçim, UE yeteneklerinin yapılandırmadaki öncelik listesiyle kesişiminden yapılır [33.501 §5.11.2]. NIA0 derlenir ama yalnızca test yapılandırmasında açılabilir; acil servis olmadığından [33.501 §5.5.2] gereği varsayılan kapalıdır.

**Karar (tek gerçekleme):** SNOW 3G, AES-CTR ve CMAC çekirdekleri ortak `crypto` kütüphanesindedir (yer: bölüm 8.1); NAS ve gNB'nin PDCP katmanı aynı kodu kullanır. İşlemciye göre yol seçimi kütüphanenin içindedir, NAS kodu mimariyi bilmez. NEA2/NIA2 için OpenSSL yalnızca birim testinde ikinci uygulamadır.

### 3.5 SUCI çözme

| Profil | Kimlik | Eğri / geçici anahtar | KDF ve şifreleme |
|---|---|---|---|
| Null | 0x0 | – | – |
| A | 0x1 | X25519, 32 oktet | ANSI-X9.63-KDF (SHA-256), AES-128-CTR, HMAC-SHA-256'nın ilk 8 okteti |
| B | 0x2 | secp256r1, sıkıştırılmış 33 oktet | aynı |

KDF çıktısı: 16 oktet şifreleme anahtarı, 16 oktet ICB, 32 oktet MAC anahtarı [33.501 §C.3.3, §C.3.4.1, §C.3.4.2]. KDF'nin SharedInfo1 girdisi UE'nin geçici açık anahtarının oktet dizisidir (Profil B'de sıkıştırılmış 33 oktet), SharedInfo2 boştur; AES-CTR sayacı ICB'den başlar [33.501 §C.3.4]. MAC, sabit zamanlı karşılaştırılır; önce MAC doğrulanır, sonra şifre çözülür. Başarısız MAC'te kayıt #9 ile reddedilir (bölüm 2.5). SUCI loglanır; çıktının en çok ilk 46 okteti (Profil B'de bir IMSI: 33 + 5 + 8) ve toplam uzunluğu yazılır.

SUCI yapısı: SUPI tipi, Home Network Identifier, Routing Indicator, Protection Scheme Id, Home Network Public Key Id, Scheme Output [23.003 §2.2B]. Birden çok ev ağı anahtarı desteklenir. Anahtar `key_id` ile bulunur ve kayıtlı profili SUCI'deki Protection Scheme Id ile aynı olmalıdır; değilse SUCI çözülemedi sayılır. `key_id` 1–255'tir; 0 yalnızca null-scheme içindir [23.003 §2.2B]. Saklama: bölüm 5.

### 3.6 Kripto kütüphanesi

**Karar: OpenSSL 3.0.2** (`libssl-dev 3.0.2-0ubuntu1.31`, kurulu; komut: `apt-cache policy libssl-dev`): MILENAGE, TUAK, SUCI, HMAC-SHA-256 (KDF), anahtar saklama ve test referansı. NEA2/NIA2 buna dahil değildir (3.4).

| İhtiyaç | OpenSSL 3.0.2 (bu makinede) |
|---|---|
| AES-128 ECB (MILENAGE), AES-128-CTR (SUCI), HMAC-SHA-256, SHA-256; yalnızca testte NEA2/NIA2 referansı olarak AES-128-CTR ve CMAC | Var |
| X25519, P-256 ECDH, X963KDF | Var; [33.501 §C.4.3.1 ve §C.4.4.1] vektörleri doğru sonuç verdi |
| MILENAGE | AES-128 üstüne yazılır; [35.208] set 3 doğru sonuç verdi |
| TUAK (1 yineleme) | SHAKE256 ile; [35.233] set 1 doğru sonuç verdi |
| AES-256-GCM (anahtar saklama) | Var (`openssl list -cipher-algorithms`) |
| SNOW 3G, ZUC | Yok |

Doğrulama, OpenSSL EVP çağrılarını kullanan ve yukarıdaki vektörleri karşılaştıran bir C++ programıyla yapıldı (`g++ -std=c++20 -O2 t.cpp -lcrypto`). Aynı vektörler `/tests` altında kalıcı birim testi olur ve iki mimaride de koşar.

Diğer adaylar (`apt-cache policy`): `libmbedtls-dev 2.28.0`, `libsodium-dev 1.0.18`, `libcrypto++-dev 8.6.0`, `libgcrypt20-dev 1.9.4`. OpenSSL, gereken ilkelleri tek kütüphanede verdiği ve kurulu olduğu için seçildi.

---

## 4. Telefon, SIM ve abone modeli

### 4.1 PLMN

PLMN yapılandırmadır (`plmn.mcc`, `plmn.mnc`); koda ve varsayılan yapılandırmaya gömülmez, boşsa süreç başlamaz. Değer telefon türüne ve ses istenip istenmediğine göre seçilir:

| Telefon | Veri | Ses (IMS, VoNR) | Dayanak |
|---|---|---|---|
| iPhone (özel 5G SA ağı: iPhone 13 ve sonrası, iOS 17+) | 999/xx (dünya geneli); ABD'de 315/010; Almanya, Belçika, Güney Kore, İsveç, Norveç ve Portekiz'de ulusal kurumun özel ağ için verdiği değer | Bu değerlerin hiçbirinde yok: özel ağlar yalnızca veri içindir | MCC ve MNC'nin ikisi de özel ağ için ayrılmış ve Apple'ca desteklenen değer olmalıdır [APPLE] |
| iPhone, 001/01 | Apple'ın listesinde yok | Apple'ın listesinde yok; çalıştığını yalnızca bir proje belgesi bildirir (iPhone 13 Pro ile Xiaomi 11T arasında VoNR) | [APPLE]; [DO5G-T §12] |
| Android | 001/01 veya 999/99 | 001/01. 999/99 kullanılmaz: telefonlar özel ağ PLMN'lerinde (belgedeki örnek 999/70) IMS'i kapatır | Veri: 001/01, uygunluk testi USIM'inin varsayılanı [34.108 §8.3.2.54] ve test PLMN'i [OPEN5GS]; OnePlus 8T, 001/01 IMSI'lı SIM ile 901/70 hücresine bağlanmıştır [SRSRAN-COTS]; 999 [E.212 Ek III]. Ses: [DO5G-T §3] |
| İki tür birlikte | 999/99 | Apple'ın desteklediği ortak değer yok; tek aday 001/01 (ikinci satırdaki kayıtla) | Satırların kesişimi |

ITU, MCC 999'u özel ağ içi kullanıma ayırır, test için MNC 99 veya 999 önerir; 999 ile roaming yapılmaz [E.212 Ek III]. Tek hücre tek PLMN yayınladığı için veri ve ses sütunundan tek değer seçilir; ses isteniyorsa ses sütunu belirleyicidir. Değer, telefonun modeli belli olunca belirlenir (bölüm 10, K2 ve K3).

**Karar:** SIM'in IMSI'ındaki PLMN ile yayınlanan PLMN aynı seçilir. **Ses için bu zorunludur:** farklıysa telefon roaming durumundadır ve VoLTE/IMS'i kapatır [DO5G-T §3]. Yalnız veri için zorunluluk değildir; farklı olursa "data roaming" açılmalıdır [OPEN5GS]. [SRSRAN-COTS] bunu bilerek yapar (SIM 001/01, hücre 901/70), çünkü bazı telefonların roaming durumunda daha kolay bağlandığını bildirir; aynı PLMN ile bağlanmayan bir telefonda denenecek ilk yapılandırma budur, ama o yapılandırmada ses çalışmaz.

### 4.2 SIM alanları

Programlama `pySim` ile yapılır [PYSIM]; ADM anahtarı üst üste 3 kez yanlış girilirse kart kilitlenir [SRSRAN-COTS].

| Dosya | Değer | Kaynak |
|---|---|---|
| Ki, OP/OPc veya TOP/TOPc | Abone kaydıyla aynı | [35.205], [35.231] |
| EF_IMSI | MCC+MNC+MSIN | [31.102 §4.2.2] |
| EF_AD, bayt 4 | MNC uzunluğu (2 veya 3) | [31.102 §4.2.18] |
| EF_ACC | Erişim sınıfı | [31.102 §4.2.15] |
| EF_HPLMNwAcT | Kendi PLMN'imiz, NG-RAN | [31.102 §4.2.54] |
| EF_FPLMN | Boş | [31.102 §4.2.16] |
| EF_UST 122, 123 | Etkin: 5GS konum ve güvenlik bağlamı dosyaları | [31.102 §4.2.8] |
| EF_UST 124 | SUCI kullanılacaksa etkin, kullanılmayacaksa kapalı | [31.102 §4.2.8] |
| EF_UST 125 | Kapalı: SUCI'yi telefon hesaplar | [31.102 §4.2.8] |
| EF_SUCI_Calc_Info (4F07) | Profil önceliği, anahtar kimliği, ev ağı açık anahtarı | [31.102 §4.4.11.8] |
| EF_Routing_Indicator (4F0A) | 4 bayt; en az bir geçerli hane (`F0FFFFFF` = 0) | [31.102 §4.4.11.11] |

IMS'li abonede ek olarak (biçimler `ims.md` 2.1, Android yetkilendirmesi `ims.md` 5.2):

| Dosya | Değer | Kaynak |
|---|---|---|
| ISIM EF_IMPI | `ims_identity.impi` ile aynı | [31.103 §4.2.2] |
| ISIM EF_DOMAIN | `ims_identity.home_domain` ile aynı | [31.103 §4.2.3] |
| ISIM EF_IMPU, ilk kayıt | Geçici IMPU (`sip:<IMSI>@<alan adı>`); varsayılan IMPU ile aynı örtük kayıt kümesindedir | [31.103 §4.2.4] |
| ISIM anahtarı, OPc | Ayrı anahtar kullanılacaksa `isim` anahtarı; ISIM USIM'in anahtarıyla programlandıysa abone `auth_app = usim` yapılır | [33.203 §8.1, §8.2] |
| ISIM EF_P-CSCF | Yazılmaz; adres PCO ile verilir | [31.103 §4.2.8] |
| ARA-M (Android) | Operatör yapılandırma uygulamasının imza özeti | `ims.md` 5.4 |

Servis 124 etkinken EF_SUCI_Calc_Info ve EF_Routing_Indicator boş kalırsa Qualcomm X55 modem USIM hatası verip 5G'yi kapatmıştır [PYSIM]. Bu yüzden SIM betiği 124'ü ancak iki dosyayı yazdıktan sonra etkinleştirir.

SUCI politikası: [33.501 §6.12.2] gereği ev ağı anahtarı yoksa telefon null-scheme kullanır. iOS, özel 5G SA ağında null-scheme SUCI'yi ve null şifrelemeyi desteklemez [APPLE]. **Karar:** Varsayılan kurulum Profil A anahtarı + NEA2; SUCI ve şifreleme ayarı Android ve iOS'ta aynıdır, PLMN telefon türüne göredir (4.1).

### 4.3 IMS'siz çalışma

Bu bölüm IMS'i kapalı aboneler (abonede IMS kaydı yok veya `ims.enabled` kapalı) içindir. IMS'li abonede kayıt 1.3 ve 2.5'e, telefon ayarları `ims.md` 5'e göredir.

| Davranış | Kaynak |
|---|---|
| Ağ "IMS voice over PS not supported" derse, "voice centric" ve tek kayıt modundaki UE 3GPP erişiminde N1 modunu kapatır ve E-UTRA'ya bağlı hücre arar; başka uygun PLMN/RAT yoksa N1'i yeniden açabilir | [24.501 §4.3.2, §4.9.2] |
| VoLTE/VoNR ayarı kapatılır; bazı Android telefonlar IMS kaydı olmayınca yaklaşık 3 dakika sonra 5G'den ayrılır (Pixel 6 için 180 s; `NR_TIMER_WAIT_IMS_REGISTRATION=-1` ile önlenir) | [SRSRAN-COTS] |
| APN, çekirdekteki DNN ile aynı olmalı; IPv4 seçimi önerilir | [SRSRAN-COTS] |
| iOS 17 ve sonrası özel 5G SA'yı yalnızca veri olarak destekler; 5G SA ayarlardan açılır | [APPLE] |

Bu abonelerde çekirdek IMS VoPS bitini 0 gönderir ve P-CSCF adresi vermez; telefon tarafındaki ayarlar test yordamına (bölüm 9.4) girer. Modele özgü davranış, telefonun modeli belli olunca yazılır (bölüm 10, K3).

### 4.4 Abone verisi modeli

| Alan | Tip | Varsayılan | Kullanan |
|---|---|---|---|
| `supi` | IMSI, 15 haneye kadar | – | Tümü |
| `algorithm` | `milenage` \| `tuak` | `milenage` | UDM |
| `k` | 16 veya 32 oktet, şifreli | – | UDM |
| `opc` | OPc 16 / TOPc 32 oktet, şifreli | – | UDM |
| `tuak_iterations`, `res_len` | tamsayı | 1, 8 oktet | UDM |
| `amf_field` | 2 oktet; IMS vektöründe ayırma biti silinir (3.3) | `8000` | UDM |
| `sqn` | 48 bit, `usim` sayacı | 0 | UDM |
| `ue_ambr_dl`, `ue_ambr_ul` | bit/s | 1 Gbit/s, 1 Gbit/s | AMF → NGAP |
| `nssai[]` | SST, SD, varsayılan bayrağı | SST 1 | AMF |
| `sessions[]` | S-NSSAI, DNN, tip, Session-AMBR, 5QI, ARP (öncelik, ön alma yetkisi, ön alınabilirlik), sabit IPv4 (isteğe bağlı), varsayılan bayrağı | `internet`, IPv4, 1 Gbit/s, 9, 8 (yok, ön alınamaz), varsayılan | SMF |
| `sessions[]`, IMS'li abonede ikinci satır | aynı | `ims`, IPv4, 4 Mbit/s, 5, 1 (var, ön alınamaz), varsayılan değil | SMF |
| `sessions[].up_integrity`, `up_ciphering` | `required` \| `preferred` \| `not_needed`; boşsa (DNN, S-NSSAI) yapılandırması | boş | SMF → NGAP |
| `blocked` | bool | false | AMF |
| `ims.impi`, `ims.home_domain` | NAI, alan adı | IMSI ve PLMN'den türetilir [23.003 §13.2, §13.3] | UDM (HSS) |
| `ims.impu[]` | SIP veya tel URI, varsayılan ve yasaklı bayrakları | `sip:+<MSISDN>@<alan adı>` (varsayılan), `tel:+<MSISDN>`, geçici IMPU (yasaklı). Varsayılan IMPU yasaklı olamaz | UDM (HSS) |
| `ims.auth_app` | `usim` \| `isim` | `usim` | UDM (HSS) |
| `ims.isim_k`, `ims.isim_opc`, `ims.isim_sqn` | Şifreli anahtarlar, 48 bit sayaç | Yalnızca `auth_app = isim` | UDM (HSS) |

1 Gbit/s, bölüm 6.1'deki hücre tepe hızının üstündedir; varsayılan AMBR hızı kısıtlamaz.

"Abonede IMS etkin" demek, IMS kaydı ile IMS DNN'li oturum satırının ikisinin de bulunması demektir. Varsayılan akışın ön alınamaz olması, varsayılan QoS kuralının akışının bırakılma riskini azaltır [23.501 §5.7.2.2]. ISIM'in algoritma ayarları (`algorithm`, `tuak_iterations`, `res_len`) aboneninkidir; anahtarı ayrı, algoritması ortak ISIM izinli bir düzendir [33.203 §8.2].

---

## 5. Abone veritabanı

**Karar: SQLite** (WAL, `synchronous=FULL`, `foreign_keys=ON`, STRICT tablolar).

| Ölçüt | SQLite | YAML dosyası | Ayrı sunucu (MongoDB vb.) |
|---|---|---|---|
| Her kimlik doğrulamada SQN'nin atomik, kalıcı yazılması | WAL'da her commit'te senkronlanır [SQLITE-WAL] | Dosyanın tamamı yeniden yazılır | Var |
| Güç kesintisi sonrası | Otomatik kurtarma [SQLITE-WAL] | Kısmi dosya riski uygulamaya kalır | Var |
| Çekirdek çalışırken abone ekleme | Okuyucu yazıcıyı engellemez [SQLITE-WAL] | Yeniden yükleme gerekir | Var |
| Ek süreç | Yok | Yok | Gerekir |

`synchronous=NORMAL` güç kesintisinde son commit'leri kaybedebilir [SQLITE-WAL]; SQN kaybı bölüm 3.3'teki hataya yol açacağı için FULL zorunludur.

Paket: `libsqlite3-dev 3.37.2-2ubuntu0.10` (kurulu; `dpkg-query -W libsqlite3-dev`). STRICT tablolar 3.37.2'de çalışıyor (yerel deneme).

```sql
CREATE TABLE meta(key TEXT PRIMARY KEY, value TEXT NOT NULL) STRICT;
INSERT INTO meta VALUES('schema_version', '1');                                -- bu dosyanın sürümü
CREATE TABLE home_key(                                                         -- ev ağı SUCI anahtarları
  key_id INTEGER PRIMARY KEY CHECK(key_id BETWEEN 1 AND 255),
  scheme INTEGER NOT NULL CHECK(scheme IN (1, 2)),                             -- 1: Profil A, 2: Profil B
  priv_enc BLOB NOT NULL, pub BLOB NOT NULL) STRICT;
CREATE TABLE subscriber(
  supi TEXT PRIMARY KEY CHECK(length(supi) BETWEEN 6 AND 15 AND supi NOT GLOB '*[^0-9]*'),
  algorithm TEXT NOT NULL CHECK(algorithm IN ('milenage', 'tuak')),
  k_enc BLOB NOT NULL, opc_enc BLOB NOT NULL,
  tuak_iterations INTEGER NOT NULL DEFAULT 1 CHECK(tuak_iterations BETWEEN 1 AND 255),
  res_len INTEGER NOT NULL DEFAULT 8,                                          -- oktet
  amf_field INTEGER NOT NULL DEFAULT 0x8000 CHECK(amf_field BETWEEN 0x8000 AND 0xFFFF),  -- ayırma biti 1
  sqn INTEGER NOT NULL DEFAULT 0 CHECK(sqn BETWEEN 0 AND 0xFFFFFFFFFFFF),
  ue_ambr_dl INTEGER NOT NULL CHECK(ue_ambr_dl BETWEEN 1000 AND 4000000000000),  -- bit/s
  ue_ambr_ul INTEGER NOT NULL CHECK(ue_ambr_ul BETWEEN 1000 AND 4000000000000),
  blocked INTEGER NOT NULL DEFAULT 0 CHECK(blocked IN (0, 1)),
  CHECK((algorithm = 'milenage' AND res_len = 8 AND tuak_iterations = 1)
     OR (algorithm = 'tuak' AND res_len IN (4, 8, 16)))) STRICT;
CREATE TABLE nssai(
  supi TEXT NOT NULL REFERENCES subscriber ON DELETE CASCADE,
  sst INTEGER NOT NULL CHECK(sst BETWEEN 0 AND 255),
  sd INTEGER NOT NULL DEFAULT 0xFFFFFF CHECK(sd BETWEEN 0 AND 0xFFFFFF),       -- 0xFFFFFF: SD yok
  is_default INTEGER NOT NULL CHECK(is_default IN (0, 1)),
  PRIMARY KEY(supi, sst, sd)) STRICT;
CREATE TABLE session(
  supi TEXT NOT NULL, sst INTEGER NOT NULL, sd INTEGER NOT NULL DEFAULT 0xFFFFFF,
  dnn TEXT NOT NULL COLLATE NOCASE,
  pdu_type INTEGER NOT NULL CHECK(pdu_type = 1),                               -- 1: IPv4 (K4)
  ambr_dl INTEGER NOT NULL CHECK(ambr_dl BETWEEN 1000 AND 4000000000000),      -- bit/s
  ambr_ul INTEGER NOT NULL CHECK(ambr_ul BETWEEN 1000 AND 4000000000000),
  five_qi INTEGER NOT NULL DEFAULT 9 CHECK(five_qi IN (5, 6, 7, 8, 9, 10, 69, 70, 79, 80)),  -- non-GBR
  arp INTEGER NOT NULL DEFAULT 8 CHECK(arp BETWEEN 1 AND 15),
  arp_can_preempt INTEGER NOT NULL DEFAULT 0 CHECK(arp_can_preempt IN (0, 1)),
  arp_preemptable INTEGER NOT NULL DEFAULT 0 CHECK(arp_preemptable IN (0, 1)),
  up_integrity INTEGER CHECK(up_integrity BETWEEN 0 AND 2),                    -- 0 required, 1 preferred, 2 not needed
  up_ciphering INTEGER CHECK(up_ciphering BETWEEN 0 AND 2),                    -- NULL: (DNN, S-NSSAI) yapılandırması
  static_ipv4 INTEGER CHECK(static_ipv4 BETWEEN 1 AND 0xFFFFFFFE),             -- 32 bit, ana makine sırası
  is_default INTEGER NOT NULL CHECK(is_default IN (0, 1)),
  PRIMARY KEY(supi, sst, sd, dnn),
  FOREIGN KEY(supi, sst, sd) REFERENCES nssai ON DELETE CASCADE) STRICT;
CREATE UNIQUE INDEX session_default ON session(supi, sst, sd) WHERE is_default = 1;
CREATE UNIQUE INDEX session_ipv4 ON session(static_ipv4) WHERE static_ipv4 IS NOT NULL;
CREATE TABLE ims_identity(
  supi TEXT PRIMARY KEY REFERENCES subscriber ON DELETE CASCADE,
  impi TEXT NOT NULL UNIQUE, home_domain TEXT NOT NULL,
  auth_app TEXT NOT NULL CHECK(auth_app IN ('usim', 'isim')),
  isim_k_enc BLOB, isim_opc_enc BLOB,
  isim_sqn INTEGER NOT NULL DEFAULT 0 CHECK(isim_sqn BETWEEN 0 AND 0xFFFFFFFFFFFF),
  CHECK(auth_app = 'usim' OR (isim_k_enc IS NOT NULL AND isim_opc_enc IS NOT NULL))) STRICT;
CREATE TABLE ims_public_identity(
  impu TEXT PRIMARY KEY,
  supi TEXT NOT NULL REFERENCES ims_identity ON DELETE CASCADE,
  is_default INTEGER NOT NULL CHECK(is_default IN (0, 1)),
  barred INTEGER NOT NULL DEFAULT 0 CHECK(barred IN (0, 1)),
  CHECK(is_default = 0 OR barred = 0)) STRICT;                                 -- varsayılan IMPU yasaklı olamaz
CREATE UNIQUE INDEX ims_default_impu ON ims_public_identity(supi) WHERE is_default = 1;
```

- **Tek yazıcı (karar):** veritabanını açan, yazan, checkpoint yapan veya kapatan her gStack süreci önce `<veritabanı>-lock` dosyasının kilidini alır (`flock`, 0600; dosya silinmez). Dosyanın adı, `-wal` gibi, sembolik bağ çözüldükten sonraki yoldan kurulur (`sqlite3_db_filename`); veritabanını bağ üzerinden açan süreç de aynı kilidi alır. Açılışta kilit ilk okumadan önce alınır: yarım kalmış işlemi SQLite o okumada geri alır. SQLite 3.7.0–3.51.2'de, bir bağlantı checkpoint'e başlarken ötekinin commit'i WAL'ı baştan yazarsa veritabanı bozulabilir (WAL-reset hatası); koşul, iki bağlantının aynı anda yazması veya checkpoint yapmasıdır [SQLITE-WAL §11], kurulu 3.37.2'de düzeltme yoktur. Kilit bu koşulu gStack süreçleri arasında ortadan kaldırır: otomatik checkpoint commit'in içindedir, kapanıştaki checkpoint yalnızca kilit alındıysa yapılır. Okuyan kilit almaz ve beklemez. Çekirdek çalışırken veritabanına kilidi bilmeyen bir programla (`sqlite3` gibi) yazılmaz; okunabilir. Kilidi tutan süreç ölünce çekirdek (kernel) kilidi bırakır. Bekleme süresi `gstack-core`'da 1 s, `gstack-subscriber`'da 10 s'dir.
- SQLite'ta UNIQUE, NULL değerleri birbirinden farklı sayar [SQLITE-NULL]; bu yüzden "SD yok" NULL ile değil 23.003'ün ayrılmış değeri 0xFFFFFF ile saklanır [23.003 §28.4.2]. NGAP ve NAS'ta bu değer SD alanı olmadan kodlanır.
- Tekillik: abone başına S-NSSAI, S-NSSAI başına DNN, S-NSSAI başına bir varsayılan DNN, tüm veritabanında bir sabit IPv4, bir IMPI, bir IMPU; abone başına bir varsayılan IMPU. DNN karşılaştırması büyük/küçük harf ayırmaz [23.003 §9.1]. Abonede olmayan dilime oturum yazılamaz. Şemada olmayan, deponun her yazmada denetlediği kurallar: abonede en az bir varsayılan dilim ve en çok 16 dilim bulunur [23.501 §5.15.3]; abone başına tek `ims` oturumu vardır. Kısıtlar SQLite 3.37.2'de denendi (`python3 -I u.py`, bellek içi veritabanı).
- Değer kısıtlarının dayanağı: `amf_field` ayırma biti 5G vektöründe 1'dir [33.501 §6.1.3.2], IMS'te üretim sırasında silinir (3.3); `res_len` MILENAGE'de 64 bit [35.206 §2.4], TUAK'ta 4, 8 veya 16 oktet [35.231 §5.1], [33.102 §6.3.7]; `tuak_iterations` ≥ 1, 8 bit [35.231 §7.2, Ek B]; `five_qi` varsayılan akış için standart non-GBR değer [23.501 §5.7.2.7, Tablo 5.7.4-1]; `pdu_type` NAS kodu [24.501 §9.11.4.11], ilk sürüm yalnızca IPv4; AMBR üst sınırı NGAP Bit Rate [38.413 §9.3.1.4], alt sınırı NAS'ın en küçük birimi 1 kbit/s [24.501 §9.11.4.14]. `static_ipv4`'ün havuzda olduğu açılışta denetlenir (7.5).
- Şema sürümü `meta.schema_version`'dadır; ilk değeri `schema.sql` yazar. Geçişler sıralı, tek işlemde uygulanır ve sürümü aynı işlemde yükseltir. Veritabanının sürümü koddakinden yeniyse süreç başlamaz, `gstack-subscriber` çalışmaz; ikisi de dosyaya hiçbir şey yazmaz.
- **Geçiş sırası:** `PRAGMA foreign_keys = OFF`, `BEGIN IMMEDIATE`, tablo değişiklikleri, `PRAGMA foreign_key_check` (satır dönerse `ROLLBACK`), `COMMIT`, `PRAGMA foreign_keys = ON` [SQLITE-ALTER]. `foreign_keys` işlem içinde değiştirilemez [SQLITE-PRAGMA]; açık kalırsa tabloyu yeniden kurarken `DROP TABLE subscriber` bağlı satırları da siler. Ölçüm (3.37.2): `OFF`, `BEGIN`'den önceyken dört bağlı satır kaldı, sonrayken dördü de silindi ve `foreign_key_check` bunu bildirmedi (`tests/core/fakes/schema_test.cpp`).
- `k`, `opc` ve ev ağı özel anahtarı açık yazılmaz. Uzun süreli anahtarlar ve SUCI özel anahtarı UDM'de korunmalıdır [33.501 §5.8.1, §5.8.2]. **Karar:** AES-256-GCM. Alan biçimi: `nonce (12 oktet, rastgele) || şifreli metin || etiket (16 oktet)`. AAD, şifreli değeri satırına ve sütununa bağlar; başka satıra kopyalanan değer çözülmez:

| Sütun | AAD (oktet dizisi) |
|---|---|
| `subscriber.k_enc` | `"subscriber.k" \|\| 0x00 \|\| supi` |
| `subscriber.opc_enc` | `"subscriber.opc" \|\| 0x00 \|\| supi` |
| `ims_identity.isim_k_enc` | `"ims_identity.isim_k" \|\| 0x00 \|\| supi` |
| `ims_identity.isim_opc_enc` | `"ims_identity.isim_opc" \|\| 0x00 \|\| supi` |
| `home_key.priv_enc` | `"home_key.priv" \|\| 0x00 \|\| key_id (1 oktet) \|\| scheme (1 oktet)` |
| `meta`, `key_check` satırı | `"meta.key_check" \|\| 0x00` |

- Anahtar şifreleme anahtarı (32 oktet, ham) veritabanından ayrı, izinleri 0600 olan bir dosyadan okunur (`db.key_file`); izin daha genişse süreç başlamaz. Dosyayı `gstack-subscriber keyfile create` üretir; komut `gstack-core`'un `User=` kullanıcısıyla koşulur (6.7), var olan dosyayı ezmez. **Dosya kaybolursa veritabanındaki anahtarlar geri gelmez:** yedeği veritabanından ayrı tutulur.
- **Yanlış anahtar dosyası:** veritabanı oluşturulurken, şemayla aynı işlemde, sabit bir metnin şifrelisi `meta.key_check` satırına onaltılık yazılır. Açılışta yalnızca bu satır çözülür; çözülmezse veya satır yoksa süreç başlamaz, `gstack-subscriber` çalışmaz; satır yoksa ileti veritabanının yeniden oluşturulmasını ister. Böylece abonesiz veritabanı da yanlış anahtarı reddeder; bir abonenin bozuk anahtarı ise yalnızca o aboneyi etkiler ve `set --keys` veya `del` ile giderilir.
- Veritabanını (0600) yalnızca `add`, `hnkey add` ve `hnkey import` oluşturur; `gstack-core` oluşturmaz, dosya yoksa veya boşsa başlamaz. Aracın komutları da veritabanının sahibi olan kullanıcıyla koşulur.
- Yönetim aracı `gstack-subscriber`; gizli anahtarları komut satırı argümanından değil stdin'den alır, hiçbir çıktıda göstermez:

| Komut | İş |
|---|---|
| `keyfile create` | `--key-file` dosyasını üretir: 0600, rastgele 32 oktet, dosya ve dizin diske yazılır; dosya varsa hata |
| `add`, `set`, `del --supi S` | Abone. `add` ve `set --keys` K ile OPc'yi stdin'den alır; `add`, SST 1 dilimini ve `internet` oturumunu da yazar |
| `add`, `set`, `del --supi S --slice SST[-SD]` | Dilim |
| `add`, `set`, `del --supi S --slice SST[-SD] --dnn D` | Oturum. `D`, 23.003 §9.1.1'in ağ kimliği kurallarına uyar [23.003 §9A] |
| `list [--supi S]` | Abone, dilim ve oturumlar; anahtar gösterilmez |
| `ims set --supi S --msisdn N --mnc-digits 2\|3 [--slice SST[-SD]] [--isim]` | IMS kaydını, üç IMPU'yu ve `ims` oturum satırını tek işlemde yazar; biri eksik kalmaz. `--mnc-digits`, IMSI'dan anlaşılamayan MNC uzunluğudur ve alan adını belirler. `--slice` verilirse `ims` oturumu o dilimde olur, başka dilimdeki silinir; verilmezse var olan yerinde kalır, yoksa ilk varsayılan dilime yazılır. `--isim` verilirse ISIM anahtarını ve OPc'yi stdin'den alır |
| `ims list` | IMPI, IMPU'lar, `auth_app`; anahtar gösterilmez |
| `ims del --supi S` | IMS kaydını ve `ims` oturum satırını tek işlemde siler; veri aboneliği kalır |
| `hnkey add --id N --profile a\|b` | Anahtar çiftini üretir, özel anahtarı şifreli yazar, açık anahtarı onaltılık basar |
| `hnkey import --id N --profile a\|b` | Var olan özel anahtarı stdin'den alır, açık anahtarı ondan hesaplar |
| `hnkey list` | `key_id`, profil, açık anahtar: EF_SUCI_Calc_Info'ya yazılacak değerler (4.2) |
| `hnkey del --id N` | Anahtarı siler; bu `key_id` ile gelen SUCI'ler artık çözülmez |

- `keyfile create` dışındaki her komut `--db` ve `--key-file` ister; seçeneklerin tamamı `--help`'tedir. Çıkış kodu: 0 yapıldı, 1 yapılamadı, 2 yanlış komut satırı.
- Ayrı UDR yoktur; `SubscriberStore` arayüzü, depolamayı değiştirmek için tek noktadır.

---

## 6. UPF kullanıcı düzlemi

### 6.1 Hücre tepe hızı

[38.306 §4.1.2], tek taşıyıcı:

```
R = 10^-6 · v · Qm · f · (948/1024) · (N_RB · 12 / Ts) · (1 − OH)   [Mbit/s]
Ts = 10^-3 / (14 · 2^µ),  µ = 1 (30 kHz)  →  Ts = 35,714 µs
v = 1 (1x1), f = 1, OH(FR1): DL 0,14, UL 0,08
N_RB [38.101-1 Tablo 5.3.2-1]: 20 MHz → 51, 40 MHz → 106
```

| Bant | N_RB | DL 256QAM (Qm=8) | UL 64QAM (Qm=6) | UL 256QAM (Qm=8) |
|---|---|---|---|---|
| 20 MHz | 51 | 109,1 Mbit/s | 87,6 Mbit/s | 116,8 Mbit/s |
| 40 MHz | 106 | 226,9 Mbit/s | 182,0 Mbit/s | 242,7 Mbit/s |

Formül TDD DL/UL paylaşımını içermez; değerler TDD hücre için üst sınırdır. UPF hedefi bu yüzden **DL 227 + UL 243 Mbit/s eşzamanlı**dır. 1400 baytlık IP paketinde: 226,9·10^6 / (1400·8) = 20 259 paket/s (DL), 242,7·10^6 / (1400·8) = 21 670 paket/s (UL).

### 6.2 Seçeneklerin değerlendirilmesi

gNB ve çekirdek aynı makinededir; N3 trafiği `lo` üzerinden geçer. N6, makinenin Ethernet veya Wi-Fi kartıdır.

| Seçenek | Bulgu | Sonuç |
|---|---|---|
| Çekirdekteki `gtp.ko` | Linux 6.8 `drivers/net/gtp.c` GTP-U uzantı başlığı üretmez ve uzantı zincirini çözmez; yalnızca IPv4. N3'te QFI taşıyan PDU Session Container zorunlu [29.281 §5.2.2.7], [38.415 §5.5.2] | Kullanılamaz |
| AF_XDP | Kart kuyruğuna bağlanır; zero-copy için sürücü desteği gerekir, yoksa SKB kopyalama moduna düşer [AFXDP]. Bu makinenin Ethernet sürücüsü `r8169` ve Wi-Fi sürücüsü `rtw88` XDP simgesi içermiyor (karşılaştırma: `igc` 42). N3 zaten `lo`'da | Kazanç yok |
| eBPF/XDP | Aynı sürücü kısıtı; NAT ve tamponlama yine kullanıcı alanı gerektirir | Kazanç yok |
| DPDK | Hugepage ve kartın `vfio`/`uio`'ya bağlanmasını ister [DPDK]; makine o kart üzerindeki normal ağ bağlantısını kaybeder. Yoklama yapan çekirdek, L1'in kullanacağı çekirdeklerden birini sürekli meşgul eder | Uygun değil |
| **TUN + tek thread, toplu soket G/Ç** | Ölçüm (6.3): DL 227 + UL 243 Mbit/s hedefinin tamamı tek E çekirdeğinin %13,4'ü | **Seçildi** |

XDP simge denetimi komutu: `nm <modül>.ko | grep -c xdp` (`/lib/modules/6.8.0-149-generic` altındaki modüller).

### 6.3 TUN ölçümü

Tek yönlendirme thread'i; DL: TUN'dan `read`, 16 oktet GTP-U başlığı (8 temel + 4 isteğe bağlı + 4 uzantı) ekleme, `sendmmsg`; UL: `recvmmsg`, başlığı atma, TUN'a `write`; 64'lük yığın, `poll`. Komut: `unshare -Urn ./b2 <IP bayt> <DL paket/s> <cpu> <b|d|u> [UL paket/s]`, 5 s, CPU governor `powersave`; hedef satırları `./b2 1400 20259 4 b 21670` ve `./b2 1400 20259 0 b 21670`.

| Yük | CPU | CPU kullanımı | Paket başına |
|---|---|---|---|
| **Hedef:** 1400 B, DL 20 259 + UL 21 670 paket/s (227 + 243 Mbit/s), kayıpsız | E (CPU 4) | %13,3–13,4 (3 koşu) | 3,18–3,22 µs |
| aynı | P (CPU 0) | %8,4–8,5 (2 koşu) | 2,02–2,04 µs |
| 5 × hedef: 1400 B, 1135 + 1213 Mbit/s, kayıpsız; makinenin %43–44'ü başka hesapla dolu | E | %83–84 | 4,02 µs |
| 100 B, DL+UL 100 000'er paket/s, kayıpsız | E | %56,3 | 2,84 µs |
| 1400 B, yalnız DL, doyum | E | 487 000 paket/s, 5,46 Gbit/s | 2,05 µs |
| 1400 B, yalnız UL, doyum | E | 510 000 paket/s, 5,71 Gbit/s | 1,96 µs |

Süre CPU saatine bağlıdır: 3,2 µs, 3,7 GHz'te ≈ 11 800 çevrim/pakettir (hesap). Gerçek UPF (`core_upf_bench`; F10, bağlanmamış soket) hedef satırında 12 400–15 200 çevrim/paket harcar, kayıp 0: CPU 10'da 1,4–1,7 GHz'te %33–45, CPU 2'de 2,4 GHz'te %22–25. 5 × hedef ≈ 8 000 çevrim/paket, yani ≥ 1,7 GHz ister: CPU 2'de kayıpsızdır, CPU 10'da 1,4–1,6 GHz'te sınır 165 000–180 000 paket/s'dir. Hücrenin gerçek tepe hızında (`phy.md` 1.5: 146 + 45 Mb/s, 17 090 paket/s) CPU 10'da pay %16–25'tir. `UDP_SEGMENT` ile (6.4) CPU 10'da yalnız DL sınırı 330 000–355 000 paket/s'dir; 5 × hedefte kayıp ≤ %1,2, CPU 2'de 0'dır.

Doyum hızı boş makinede 40 MHz DL tepe hızının 5460 / 226,9 ≈ 24 katıdır; makinenin %43–44'ü doluyken 3,7–3,8 Gbit/s'e (≈ 16 kat) iner. Bu ölçüm `/tests` altına kıyaslama testi olarak alınır ve her sürümde tekrarlanır.

### 6.4 Yapı

```
              cmd ring (SPSC) + eventfd            olay ring'i + eventfd
 core-ctrl ─────────────────────────> core-upf ─────────────────────────> core-ctrl
                                       │  poll(TUN'lar, N3 UDP, cmd eventfd)
              DL: TUN[dnn] ─> UE IP tablosu[dnn] ─> PDR/QER/FAR ─> GTP-U ekle ─> sendmmsg(N3)
              UL: recvmmsg(N3) ─> TEID tablosu ─> kaynak IP kontrolü ─> PDR/QER ─┬─> TUN[dnn]
                                                hedef aynı DNN'de bir UE ise    └─> DL yolu (UE IP tablosu)
```

- **N3 yerel adresi:** gNB ve UPF aynı makinededir ve ikisi de UDP 2152 dinler; G-PDU, Echo Request ve Error Indication hedef portu 2152'dir [29.281 §4.4.2.1, §4.4.2.3, §4.4.2.4]. **Karar:** her uç kendi adresine bağlanır: UPF `n3.address` = 127.0.0.1, gNB 127.0.0.2; `127.0.0.0/8` `lo` üzerinde olduğundan adres eklemek gerekmez. `INADDR_ANY` (0.0.0.0) yapılandırma denetiminde reddedilir; bu makinede iki ayrı adrese bağlanma başarılı, ardından 0.0.0.0'a bağlanma `EADDRINUSE` verdi (`python3 -I`, `socket.bind`). Soket `SO_REUSEADDR`/`SO_REUSEPORT` ile açılmaz; açılırsa çakışma gizlenir. UL TNL bilgisindeki adres `n3.address`'tir. UERANSIM'in hazır yapılandırmasında `gtpIp` 127.0.0.1'dir (`config/custom-gnb.yaml`, `config/open5gs-gnb.yaml`) ve UPF ile çakışır; birlikte çalışma testi (I1) onu 127.0.0.2 yapar.
- `core-upf` tek thread'dir ve oturum tablosunun tek sahibidir; kontrol thread'i kuralları halka tamponla gönderir. Veri yolunda kilit, atomik okuma dışında paylaşım ve heap ayırma yoktur.
- TEID tablosu: TEID'nin alt bitleri doğrudan dizin, üst bitler nesil sayacı; bırakılan TEID hemen yeniden kullanılmaz. UE IP tablosu: DNN başına, havuz içi doğrudan dizin.
- DNN başına bir TUN vardır (`internet`: `gstun0`, `ims`: `gstun1`); hepsini aynı `core-upf` thread'i okur.
- Oturum kuralları [23.501 §5.8.2.11] modeliyle: PDR (öncelik, UE IP, TEID, QFI, SDF süzgeci), FAR (forward / buffer / drop), QER (QFI, MBR, MFBR, AMBR, kapı), URR (sayaç). PDR'ler öncelik değerine göre küçükten büyüğe denenir [23.501 §5.7.1.9]; ses PDR'leri (UL: karşı ucun IP'si ve portu; DL: karşı ucun IP'si ve UE'nin portu; kaynak port süzülmez) varsayılan PDR'den önce gelir.
- **Varsayılan PDR süzgeci (karar):** `ims` oturumunun varsayılan akışı yalnızca P-CSCF ile konuşur (`ims.md` 1.3): UL süzgecinin hedefi, DL süzgecinin kaynağı `dnns[].pcscf`'dir. P-CSCF'si olmayan DNN'de varsayılan PDR tümünü eşleştirir. Hiçbir PDR'ye uymayan paket iki yönde de atılır ve sayılır; DL için bu standart davranıştır [23.501 §5.7.1.5]. UE'deki varsayılan QoS kuralı tüm paketleri QFI 5'e eşlediği için (2.6) süzgeci UPF uygular; yoksa bir UE, PCF yetkisi olmadan 5QI 5 önceliğiyle başka UE'ye trafik gönderebilirdi.
- UL paketinin QFI'si ile süzgeci eşleşen PDR'nin QFI'si farklıysa paket atılır ve sayılır; UE ses dışı trafiği QFI 2'ye koyamaz [23.501 §5.7.1.7].
- DL GTP-U: PDU Session Container, PDU type 0 (QFI) [38.415 §5.5.2.1]; UL: PDU type 1'den QFI okunur [38.415 §5.5.2.2].
- UL iç kaynak IP'si oturumun IP'si değilse paket atılır ve sayılır.
- **UE'ler arası anahtarlama (karar):** UL PDR ve QER'den geçen paketin hedef IP'si aynı DNN'in UE IP tablosunda bulunursa paket TUN'a yazılmaz, hedef oturumun DL PDR'sine girer; QFI, DL MFBR, tampon ve paging kuralları hedef oturumunkidir. İki telefon arasındaki RTP böylece çekirdek yığınına uğramaz. `ims`'te UE'den UE'ye yalnızca iki oturumun da ses PDR'sine uyan paket geçer. Hedef adres havuzda ama oturumsuzsa paket atılır. P-CSCF adresi (`10.46.0.1`) bir UE adresi değildir; SIP ve ESP `gstun1`'e gider. Tablo DNN başına olduğundan `internet` ile `ims` arasında geçiş yoktur.
- Echo Request'e yanıt [29.281 §7.2.1, §7.2.2]; bilinmeyen TEID'de Error Indication [29.281 §7.3.1], [23.527 §5.2.1], yeniden başlatmadan sonra yapılandırılabilir süre boyunca gönderilmez [23.527 §4.3.2]. TEID'si 0 olan G-PDU atılır ve yanıtlanmaz [29.281 §7.3.1].
- Length alanı datagramın boyuna uymayan GTP-U paketi atılır ve sayılır, yanıtlanmaz [29.281 §9.1] (`ran-protocols.md` 7.3).
- **Uzantı başlıkları:** tanınmayan ve anlaşılması zorunlu (tip oktetinin 8. biti 1) uzantı taşıyan G-PDU veya istek atılır, loglanır ve gönderene Supported Extension Headers Notification döner: liste yalnızca 0x85 (PDU Session Container), S = 1, hedef port 2152 [29.281 §5.1, §5.2.1, §7.2.3, §4.4.2.5]. Zorunlu olmayan bilinmeyen uzantı atlanır, paket işlenir. Bu mesaj alınırsa sayılır ve `error` loglanır, yanıt verilmez; UPF'nin gönderdiği tek uzantı 0x85'tir ve N3'te zorunlu olduğundan [29.281 §5.2.2.7] onsuz gönderim denenmez. İki durumda da log saniyede en çok bir satırdır (karar).
- GBR akış bırakılınca akışın PDR ve QER'leri silinir, tünel değişmez.
- Bırakmada End Marker [29.281 §7.3.2.3] yalnızca gNB tarafı TEID değiştiğinde gönderilir.
- Sayaçlar thread'e özel dizide tutulur, kontrol thread'i periyodik okur.

**DL tamponlama:** CM-IDLE'da FAR=buffer. Oturum başına sınırlı halka; ilk pakette `DownlinkDataReport` olayı üretilir, SMF → AMF → paging zinciri başlar [23.501 §5.8.3.2, 23.502 §4.2.3.3]. Kullanıcı düzlemi açılınca paketler sırayla iletilir. **Karar:** sınır DNN başınadır, aşılırsa en eski atılır; değerler gerçek telefonla ölçülerek ayarlanır:

| DNN | Paket | Süre |
|---|---|---|
| `internet` | 512 | 5 s |
| `ims` | 64 | Paging yordamının sonuna kadar (en çok 3 × T3513 = 12 s) |

Tampon belleği DNN başına 16 dolu tamponluktur (paket başına 2 KB; `internet` 8192, `ims` 1024 paket). Dolunca, hangi oturumun olursa olsun, DNN'in en eski paketi atılır ve sayılır. Kullanıcı düzlemi açılınca bekleyen paketler o anki PDR ve kapıya göre yeniden sınıflanır; AMBR, MBR ve MFBR'den ikinci kez düşülmez [29.244 §5.2.4.2].
- Aynı gNB adresine giden, aynı boydaki ardışık datagramlar `UDP_SEGMENT` ile tek mesajda gönderilir. Çekirdek `EIO`, `EINVAL` veya `EMSGSIZE` döndürürse UPF tek tek göndermeye geçer.
- **Anahtarlama (karar):** aynı DNN'deki iki UE arasındaki paketin TTL'si 1 azaltılır [RFC 1812 §5.3.1, RFC 1624 §3]. TTL'si ≤ 1 veya `ue_mtu`'dan büyük paket anahtarlanmaz, TUN'a yazılır; ICMP yanıtını ve parçalamayı çekirdek yapar.

**Boştaki UE'ye gelen arama** [23.502 §4.2.3.3]:

1. P-CSCF'nin INVITE'ı `gstun1`'den `ims` oturumuna gelir; FAR=buffer olduğu için paket tutulur ve `DownlinkDataReport` (QFI 5) üretilir.
2. SMF, N2 SM bilgisiyle `n1n2_transfer` çağırır. UE CM-IDLE ise AMF, TAI list'teki hücrelere PAGING gönderir (UE Paging Identity = 5G-S-TMSI, varsa `Paging DRX`), T3513 ile en çok 3 deneme. Yeni 5G-GUTI onaylanmadıysa eskisi ve yenisi birlikte geçerlidir [24.501 §5.4.4.6 a, b 1]. **Karar:** her denemede ikisiyle de PAGING gönderilir. Standart önce eskisini denemeye izin verir ama zorunlu tutmaz; o yol aramayı geciktirir. UE CM-CONNECTED ama `ims` oturumunun kullanıcı düzlemi kapalıysa paging yapılmaz, doğrudan PDU Session Resource Setup gönderilir.
3. SERVICE REQUEST gelince yalnızca verisi bekleyen veya UE'nin istediği oturumların kaynakları kurulur; tampon sırayla boşaltılır, INVITE telefona ulaşır. 5G-GUTI yenilenir (2.5).
4. UE yanıt vermezse AMF, SMF'ye `n1n2_failed` bildirir; SMF tamponu boşaltır, FAR=buffer kalır ve sonraki paket yeni paging başlatır. INVITE işlemi P-CSCF–UE arasında 64 × T1 = 64 × 2 s = 128 s sürdüğünden [24.229 Tablo 7.7.1] 12 s'lik paging bu sürenin içindedir.

Ses akışı kurulurken UE boştaysa (PCC kuralı INVITE'tan önce gelirse) aynı yordam N1 ve N2 SM iletimiyle tetiklenir.

### 6.5 IP atama

- IPv4, NAS içinde PDU address IE ile verilir [23.501 §5.8.2.2.1], [24.501 §6.2.4.2]. IPv6 (SLAAC, SMF'nin Router Advertisement göndermesi [23.501 §5.8.2.2.3]) ilk sürümde yok (bölüm 10, K4).
- **Karar:** DNN başına bir havuz ve bir TUN:

| DNN | Havuz | TUN | TUN adresi |
|---|---|---|---|
| `internet` | `10.45.0.0/16` | `gstun0` | `10.45.0.1` |
| `ims` | `10.46.0.0/16` | `gstun1` | `10.46.0.1` = P-CSCF adresi |

- Boş liste FIFO'dur; bırakılan adres en son sıraya girer. Sabit IP abone kaydından gelir, DNN'inin havuzunda olmalıdır ve boş listeden çıkarılır: `app` açılışta abonelerin sabit adreslerini DNN yapılandırmasıyla SMF'ye verir (`DnnConfig::static_addresses`). Çalışırken eklenen sabit adres ilk istekte listeden çıkar; o an başka oturumdaysa istek #26 ile reddedilir, adres boşalınca yalnızca sahibine verilir.
- DNS sunucusu ve P-CSCF adresi yapılandırmadan, UE'ye PCO ile verilir (2.6).
- `ims` için IPv6 gerekmez: ağ yalnızca IPv4 verirse UE IPv4 ile devam eder [NG.114 §4.9].

### 6.6 MTU

N3 `lo` üzerindeyken (`/sys/class/net/lo/mtu` = 65536) 1500 baytlık iç paket parçalanmaz. N3, 1500 MTU'lu bir ağdan geçerse UE'ye 1358 verilmelidir [23.501 §5.6.10.4]. **Karar:** `ue_mtu` varsayılanı N3 yerel adresinin arayüz MTU'sundan hesaplanır: MTU − 142, en çok 1500 [23.501 §5.6.10.4 NOTE 2]. Değer UE'ye PCO 0x0010 ile gönderilir.

TUN MTU'sunu root ile çalışan betik yazar (6.7); `gstack-core` yalnızca okur (`SIOCGIFMTU`) ve `ue_mtu` ile farklıysa iki değeri yazıp hata koduyla çıkar. Nedeni: TUN'un sahibi olan yetkisiz süreç arayüze bağlanabilir ve MTU'yu okuyabilir, ama `SIOCSIFMTU` `EPERM` döndürür (ölçüm: `unshare -Urn`, `setpriv --bounding-set -all --inh-caps -all --no-new-privs ./a gstun0`; CAP_NET_ADMIN ile aynı çağrı başarılı). Betik ile süreç aynı değeri kullansın diye betik ağ ayarlarını kendisi hesaplamaz; `gstack-core --config <dosya> --print-net` çıktısından alır.

### 6.7 NAT ve izinler

- N6 çıkışı Linux yönlendirmesi ve nftables `masquerade` ile yapılır. `nftables 1.0.2-1ubuntu3.1` kurulu. Kural yalnızca kaynak adresi `internet` havuzunda olan paketleri kapsar. Uygulama içinde NAT yazılmaz; conntrack bu işi yapar. NAT'lı uçtan uca hız 6.3'te ölçülmedi; 9.3'teki iperf3 adımında ölçülür.
- **Karar:** Ayrıcalık isteyen adımlar `scripts/host/net.sh {check|apply|revert}` betiğindedir: `modprobe sctp`, `ims.enabled` açıksa `modprobe -a esp4 xfrm_user` (yüklenemezse `ims.require_ipsec` açıkken hata, kapalıyken uyarı), DNN başına kullanıcıya ait kalıcı TUN (`ip tuntap add dev gstun0 mode tun user <kullanıcı>`), adres ve MTU, `ims.test_address` verilmişse `gstun1`'e ikinci adres (`10.47.0.1/32`; yalnızca SIPp test ucu için, `ims.md` 10.1), `net.ipv4.ip_forward=1` (şu an 0), kendi `gstack` nftables tablosu ve gerekirse aşağıdaki geçiş kuralı. Betik idempotenttir. `check`, `sctp`, `esp4` ve `xfrm_user`'ın çalışan çekirdekte bulunduğunu da denetler. Orin NX'in çekirdeğinde `esp4`, `seqiv` (AES-GCM ve AES-GMAC SA'larının IV üreteci) ve `nft_ct` yoktur; üçü modül olarak ayrıca derlenir (`orin-nx.md` 2.4). Orada `apply` üçünü de yükler, `check` üçünü de denetler ve her algoritma çifti (`orin-nx.md` 2.4) için bir deneme SA'sı kurup siler: `seqiv`, `authenc` ve `gcm` SA kurulurken adla aranır, eksiklikleri modül yüklenirken görülmez.
- `gstack-core` root olmadan çalışır: kullanıcıya ait TUN'a bağlanmak CAP_NET_ADMIN istemez [TUNTAP]; 38412 ve 2152 portları 1024'ün üstündedir.
- **`ims` ağının ayrılması:** UE ile P-CSCF arasında NAT olmamalıdır [23.228 §Y.5]; P-CSCF aynı makinede `gstun1` adresinde dinlediği için yönlendirme de gerekmez. **Karar:** `gstack` tablosunun forward zincirinin ilk iki kuralı `iifname "gstun1" drop` ve `oifname "gstun1" drop`'tur; `drop` sonraki zincirlerde geri alınamaz [NFT]. Ağ ad alanında denendi: `gstun1`'den dışarıya ve `gstun0` ağına, `gstun0`'dan `gstun1` ağına giden dokuz paketin dokuzu da atıldı (`unshare -Urn`, `nft list chain inet gstack forward` sayaçları).
- **GTP-U'nun UE'lere kapatılması (karar):** gNB ayrı makinedeyse UE'nin paketi N6 ve `masquerade` üzerinden gNB'nin UDP 2152'sine ulaşır (`unshare -Urn` içinde denendi); geçerli bir TEID'yi tutturan UE başka bir UE'ye paket sokabilirdi. `net.sh` bu yüzden her TUN için `gstack` tablosunun forward zincirine, `accept` kurallarından önce, `iifname "<tun>" udp dport 2152 drop` kuralı yazar. `n3.address` veya AMF'nin N2 adresi `lo` dışında bir arayüzdeyse UE'nin paketi forward zincirine uğramadan yerel sokete ulaşır (`unshare -Urn` içinde denendi: kuralsız ulaştı, kuralla ulaşmadı). Bu yüzden aynı tablonun input zincirine de her TUN için `iifname "<tun>" udp dport 2152 drop` ve `iifname "<tun>" sctp dport 38412 drop` yazılır; ikincisi UE'nin kendini gNB olarak tanıtmasını engeller.
- **P-CSCF'nin korumalı portları (karar):** `ims.enabled` açıksa `net.sh`, aynı input zincirine `iifname "gstun1" udp dport { 5100-5163, 6100-6163 } meta secpath missing drop` kuralını ve `tcp dport` ile aynısını yazar. Bu portlarda P-CSCF yalnızca SA üzerinden gelen mesajı kabul etmelidir [33.203 §7.1]; Kamailio ise mesajın ESP'den çıkıp çıkmadığını göremez. Kayıttan önceki 5060 açık kalır. Ağ ad alanında denendi: kuralla iki telefonun kaydı, yenilemesi ve araması UDP ve TCP'de tamamlandı, atılan paket 0; ESP'siz gönderilen üç paketin üçü atıldı.
- **Korumalı portlardan çıkan (karar):** SA takımı bitince Kamailio, yanıtsız kalan NOTIFY'ı korumalı porttan ESP'siz yineler; [33.203 §7.1] buna izin vermez. `net.sh` bu yüzden `gstack` tablosunun output zincirine `oifname "gstun1" udp sport { 5100-5163, 6100-6163 } rt ipsec missing drop` kuralını ve `tcp sport` ile aynısını yazar. Ağ ad alanında denendi: ESP'siz paket 0'a indi; kayıt, yenileme ve aramada atılan paket olmadı.

**Yeniden başlatmada kalıcılık.** TUN, `ip_forward` ve nft tablosu çekirdek belleğindedir; makine yeniden başlayınca kaybolur. **Karar:** systemd birimleri:

| Birim | İçerik |
|---|---|
| `gstack-net.service` | `Type=oneshot`, `RemainAfterExit=yes`, `Wants=network-online.target`, `After=network-online.target nftables.service ufw.service docker.service`, `WantedBy=multi-user.target`; `ExecStart=net.sh apply`, `ExecStop=net.sh revert` |
| `gstack-core.service` | `Requires=` ve `After=gstack-net.service`; `User=` root olmayan kullanıcı; `ExecStartPre=+net.sh apply`; `LimitMEMLOCK=1G` (Orin NX'te `2G`): `realtime: strict` kipinde `mlockall` zorunludur (`platform.md` 4.9), systemd'nin varsayılan sınırı 8 MB'tır (`systemctl show -p DefaultLimitMEMLOCK`); `Restart=on-failure` |
| `gstack-ims-pcscf.service` | `BindsTo=` ve `After=` `gstack-core.service gstack-ims-icscf.service gstack-ims-scscf.service`; `AmbientCapabilities=CAP_NET_ADMIN`, `CapabilityBoundingSet=CAP_NET_ADMIN` (IPsec ilişkilerini kurmak için) |
| `gstack-ims-icscf.service` | `BindsTo=gstack-core.service gstack-ims-pcscf.service`, `After=gstack-core.service gstack-ims-scscf.service`; `CapabilityBoundingSet=` boş |
| `gstack-ims-scscf.service` | `BindsTo=gstack-core.service gstack-ims-pcscf.service`, `After=gstack-core.service`; `CapabilityBoundingSet=` boş |
| `gstack-core.service.d/ims.conf` | Yalnızca IMS kuruluysa: `Upholds=` üç IMS birimi; `ExecStartPre=-+/opt/gstack/scripts/ims/gen_site.py`: Kamailio'nun ortak değerlerini `core.yaml`'dan üretir (`ims.md` 6.3). `-`, betik hata verse de çekirdeğin başlamasını sağlar; `+` ile betik root olarak çalışır ve `/run/gstack-ims` root'a ait kalır (`ims.md` 6.6) |

`Requires=` ile `After=` birlikte, ağ birimi başarısızsa çekirdeği başlatmaz; `+` öneki yalnızca o komutu tam yetkiyle çalıştırır [SYSTEMD]. CAP_NET_ADMIN yalnızca P-CSCF birimindedir; `gstack-core`, I-CSCF ve S-CSCF almaz. IMS birimlerinin ortak ayarları `ims.md` 6.6'dadır. `BindsTo=`, bağlı olunan birim durunca bu birimi de durdurur; `Upholds=`, duran birimi yeniden başlatır [SYSTEMD]. Böylece bir CSCF veya çekirdek ölünce üç CSCF birlikte temiz durumla başlar. Çekirdek IMS birimlerine bağlı değildir: IMS çökmesi veri oturumlarını kesmez (7.4). `apply`'ın her çekirdek başlangıcında yinelenmesi, açılıştan sonra başka bir güvenlik duvarının kuralları değiştirdiği durumu düzeltir. Kalıcılık için `/etc/nftables.conf`, `sysctl.d` ve NetworkManager dosyaları değiştirilmez; tüm ayar tek betikte kalır ve `revert` ile geri alınır.

**Başka forward zincirleri.** nftables'ta `accept` yalnızca bulunduğu taban zinciri bitirir; aynı kancadaki sonraki bir taban zincir paketi yine düşürebilir [NFT]. `gstack` tablosundaki `accept`, `policy drop` olan bir `FORWARD` zincirini bu yüzden aşamaz. Kural, düşüren zincirin sahibinin öngördüğü yere eklenir:

| Durum | `net.sh apply` |
|---|---|
| Docker (`DOCKER-USER` zinciri var). `ip_forward`'ı Docker açarsa `FORWARD` politikasını DROP yapar [DOCKER] | `iptables -I DOCKER-USER -i gstun0 -j ACCEPT` ve `iptables -I DOCKER-USER -o gstun0 -m conntrack --ctstate RELATED,ESTABLISHED -j ACCEPT`; önce `-C` ile varlık denetimi |
| ufw etkin (`DEFAULT_FORWARD_POLICY="DROP"`) | `ufw route allow in on gstun0 out on <n6>` [UFW]; dönüş yönünü ufw'nin `before.rules` dosyasındaki RELATED,ESTABLISHED kuralı geçirir |
| `ip filter FORWARD` politikası DROP, sahibi yukarıdakiler değil | Aynı iki kural `iptables -I FORWARD` ile |
| forward kancasında `policy drop` olan başka bir taban zincir | Betik kural yazmaz; tablo ve zincir adını basıp hata koduyla çıkar, çekirdek başlamaz |

Son adımda betik `nft -j list ruleset` ile forward kancasındaki tüm taban zincirleri yeniden denetler. Bu makinede `iptables` nf_tables sürümüdür (`iptables v1.8.7 (nf_tables)`), kuralları `nft` çıktısında görünür. Şu anki durum: Docker Engine kurulu değil (`docker` komutunu `podman-docker 3.4.4` verir, `docker.io` kaldırılmış; `dpkg -l`); ufw kurulu ama `ENABLED=no`, etkinleştirilirse yönlendirme politikası DROP'tur (`/etc/ufw/ufw.conf`, `/etc/default/ufw`). Orin NX'in ISO kurulumunda Docker'ın bulunduğu varsayılır (`orin-nx.md` 2.1); orada tablonun ilk satırı geçerlidir.

### 6.8 QoS

| Düzey | Değer / uygulayan | Kaynak |
|---|---|---|
| Varsayılan akış, `internet` | QFI 1, 5QI 9 (non-GBR, öncelik 90, PDB 300 ms, PER 10^-6), ARP 8 | [23.501 Tablo 5.7.4-1, §5.7.2.7] |
| Varsayılan akış, `ims` | QFI 5, 5QI 5 (non-GBR, öncelik 10, PDB 100 ms, PER 10^-6), ARP 1 | [23.501 Tablo 5.7.4-1], [NG.114 §4.5.1.1] |
| Ses akışı, `ims` | QFI 2, 5QI 1 (GBR, öncelik 20, PDB 100 ms, PER 10^-2, pencere 2000 ms), ARP 2; ön alma yetkisi var, ön alınamaz | [23.501 Tablo 5.7.4-1], [NG.114 §4.5.2] |
| Varsayılan QoS kuralı | Tümünü eşleştiren süzgeç, UL+DL, en düşük öncelik | [24.501 §9.11.4.13], [23.501 §5.7.1.9] |
| Session-AMBR | UPF, UL ve DL; yalnızca non-GBR akışlar | [23.501 §5.7.1.8, §5.7.2.6] |
| UE-AMBR | gNB, UL ve DL; AMF, NGAP ile gönderir | [23.501 §5.7.1.8] |
| SDF başına MBR | UPF, UL ve DL; GBR akışta zorunlu | [23.501 §5.7.1.8] |
| MFBR | UPF yalnızca DL; gNB UL ve DL | [23.501 §5.7.1.8] |
| GFBR | gNB: kabul denetimi ve çizelgeleme (`ran-protocols.md` 2.4.1) | [23.501 §5.7.2.5] |

Session-AMBR, oturum ve yön başına token bucket ile uygulanır; aşan paket atılır. Kova derinliği hız × 2 s'dir. AMBR ölçüm penceresi standart değerdir ve Session-AMBR ile UE-AMBR için aynıdır [23.501 §5.7.2.6 NOTE]; değeri UE'nin Session-AMBR uygulaması için 2 s olarak verilir [24.501 §6.2.5.1.2]. UPF, UE ve gNB (`ran-protocols.md` 2.4.1) aynı pencereyi kullanır; değer sabittir, yapılandırılmaz.

SDF MBR ve MFBR de token bucket ile uygulanır. **Karar:** derinlik, hız × 2000 ms'lik ortalama penceresidir (gNB'nin kovasıyla aynı, `ran-protocols.md` 2.4.1).

**Kural kaynağı:** varsayılan akışın 5QI, ARP ve Session-AMBR'si abonelikten gelir; ek akış yalnızca PCF'nin dinamik kuralıyla açılır, yapılandırmada statik akış kuralı yoktur. PCF kuralı, P-CSCF'nin AAR'ındaki medya bileşeninden üretir [29.513 Tablo 7.2.3-1, Tablo 7.2.3-2, Tablo 7.3.3-1]. **Karar:** hız, yön ve RTCP bilgisi `Codec-Data` içindeki SDP'den, IP ve portlar `Flow-Description`'dan alınır; Kamailio'nun `Max-Requested-Bandwidth` ve `Flow-Status` alanları kullanılmaz, çünkü iki UE için aynı gelir (`ims.md` 3.3).

| Alan | Değer |
|---|---|
| 5QI | `audio` → 1. **Karar:** `ims.media_types` dışındaki medya (`video` dahil) `REQUESTED_SERVICE_NOT_AUTHORIZED` ile reddedilir [29.514 §4.2.2.2]; 5QI 2 aynı yapıyla eklenir |
| SDP'nin sahibi | `Codec-Data`'nın `uplink`/`downlink` etiketine bakılmaz: Kamailio onu arama yönüne göre sabit yazar ve aranan tarafın re-INVITE'ında ters gelir. `m=` portu `Flow-Description`'daki UE portuna eşit olan SDP UE'den gelmiştir, öteki UE'ye gönderilmiştir. **İki port aynıysa** sahip belirlenemez: iki yönde de iki hızın büyüğü kullanılır, tek yönlü kapı iki yönde açılır (`ims.md` 3.3) |
| Kural sayısı | Medya bileşeni başına RTP ve RTCP için birer kural; `a=rtcp-mux` anlaşılmışsa tek kural |
| RTP MBR'si | UL: UE'ye gönderilen SDP'nin, DL: UE'den gelen SDP'nin `b=` satırı. `b=TIAS` ve `a=maxprate` birlikte varsa TIAS + 320 bit × maxprate; yoksa `b=AS` × 1000; ikisi de yoksa 42 kbit/s (`ims.md` 3.3) |
| RTCP MBR'si | RS + RR. Yalnızca biri varsa onunla RTP hızının %5'inin büyüğü; ikisi de yoksa %5. `rtcp-mux`'ta RS + RR (ikisi de yoksa %5) RTP hızına eklenir |
| ARP | 2; ön alma yetkisi var, ön alınamaz (`ims.md` 3.1) |
| GBR | = MBR |
| Süzgeçler | UL: hedef, UE'ye gönderilen SDP'nin adres ve portu. DL: kaynak aynı adres, hedef UE'nin adresi ve UE'den gelen SDP'nin portu. RTCP portu `a=rtcp`, yoksa RTP portu + 1. Kaynak port kullanılmaz |
| Kapı | RTP: yön SDP **yanıtından** alınır; teklifte `inactive` varsa o geçerlidir [29.513 Tablo 7.2.3-2 NOTE 4]. Yanıt UE'den geldiyse `sendonly` yalnızca UL, `recvonly` yalnızca DL açar; UE'ye gönderildiyse tersi. `inactive` ikisini kapatır; yön satırı yoksa ikisi açıktır. RTCP ve `rtcp-mux` akışı her zaman iki yönde açıktır |
| Oturum bağlama | UE'nin IP adresi, DNN = IMS DNN'i; oturum bulunamazsa istek `PDU_SESSION_NOT_AVAILABLE` ile reddedilir [29.513 §6.2], [29.514 §4.2.2.2] |

Örnek: EVS 24,4 kbit/s, IPv4, `b=AS:42`, `b=RS:8000`, `b=RR:6000` → RTP 42 000, RTCP 14 000 bit/s; akışın GFBR ve MFBR'si 42 × 1000 + 8000 + 6000 = 56 000 bit/s.

---

## 7. Süreç yaşam döngüsü ve hata davranışı

### 7.1 Thread'ler

| Thread | İş |
|---|---|
| `core-ctrl` | `epoll`: SCTP, zamanlayıcılar, sinyaller, UPF olayları, Diameter; AMF, SMF, PCF, AUSF, UDM, SQLite |
| `core-upf` | Kullanıcı düzlemi (6.4) |

Kontrol düzlemi tek thread'dir; bu yüzden NF modüllerinde kilit yoktur ve çağrı sırası belirlidir. `dia` da aynı `epoll`'dadır, kendi thread'i yoktur. NF arayüzleri yalnızca `core-ctrl`'den çağrılır. CPU ataması makineye özgü yerleşim dosyasından gelir (`platform.md` 2.4). Çekirdek ağın isteği iki makinede aynıdır: `core-upf` ve `core-ctrl`, L1, MAC ve radyo thread'lerinin CPU'larının dışında çalışır.

### 7.2 Başlatma ve kapatma

Başlatma sırası (bir adım başarısızsa süreç hata koduyla çıkar):

1. Yapılandırma okunur ve şemayla doğrulanır (7.5).
2. `zero_openssl_memory()` OpenSSL'in ilk çağrısından önce kurulur (OpenSSL'in bıraktığı bellek silinir). Ardından kripto öz sınaması: MILENAGE, TUAK, NIA1/2, NEA1/2, Profil A/B için birer bilinen yanıt.
3. Veritabanı açılır: şema sürümü, `quick_check`, şema geçişi, anahtar dosyasının denetimi (bölüm 5).
4. Her DNN'in TUN'una bağlanılır, adresi ve MTU'su yapılandırmayla karşılaştırılır (6.6), N3 soketi `n3.address`'e bağlanır, `core-upf` başlar.
5. SCTP dinlemeye geçilir, hazır bildirimi loglanır.
6. `ims.enabled` açıksa `ims.diameter.address`:`ims.diameter.port` (TCP) dinlenir. Çekirdek CSCF'leri beklemez; üçü de bağlanana kadar IMS durumu `down`'dır.

SCTP: gNB başına tek ilişki, `SCTP_NODELAY`, PPID 60; akış 0 UE'ye bağlı olmayan sinyalleşmeye, diğer akışlar UE'ye bağlı sinyalleşmeye ayrılır [38.412 §7]. Akış sayısı (33), mesaj sınırı (256 KiB) ve sessiz gNB'nin algılanma süresi iki uçta aynıdır: `ran-protocols.md` 7.1.

- `on_connected()` 2'den az akış bildirirse veya ilişki açıkken `send()` `false` dönerse AMF ilişkiyi kapatır (karar, `ran-protocols.md` 7.1).
- **gNB'nin ilişkiyi yeniden başlatması** (aynı uçta ikinci `on_connected()`) kopma sayılır: o gNB'nin UE'leri yerel olarak CM-IDLE yapılır, DL FAR=buffer (7.4), gNB'nin yapılandırması silinir ve NG SETUP REQUEST beklenir [38.413 §8.7.1].
- **Aynı gNB'nin ikinci ilişkisi (karar):** Kurulu bir gNB'nin Global RAN Node ID'siyle yeni bir ilişkiden gelen NG SETUP REQUEST kabul edilirse eski ilişki kapatılır ve UE'leri yerel olarak CM-IDLE yapılır, çünkü NG Setup önceki yapılandırmayı ve UE bağlamlarını siler [38.413 §8.7.1.1]. SCTP sessiz kopmayı 28–33 s sonra bildirir (`ran-protocols.md` 7.1); gNB daha önce dönebilir. Ek TNL ilişkisi desteklenmez: NG Setup'sız ilişkide gelen RAN CONFIGURATION UPDATE [38.412 §7], RAN CONFIGURATION UPDATE FAILURE ile reddedilir [38.413 §10.4].
- **Dinleyen soket `SO_REUSEADDR` ile açılır (karar):** önceki sürecin ilişkisi, yanıt vermeyen bir gNB'nin kapanış onayını beklerken portu tutar ve yeniden başlayan çekirdek `EADDRINUSE` alırdı. Çakışma gizlenmez: SCTP'de aynı adrese ikinci dinleyici yine reddedilir (`tests/common/sctp`). GTP-U soketindeki yasak (6.4) sürer.

Kapatma (SIGTERM): yeni bağlantı ret gönderilmeden bırakılır (2.5); CM-CONNECTED UE'lere "re-registration required" ile DEREGISTRATION REQUEST gönderilir, en çok 2 s beklenir, UE bağlamları bırakılır, SCTP kapatılır, veritabanı checkpoint'lenir.

### 7.3 Saklanan ve saklanmayan durum

| Durum | Saklama | Yeniden başlatma sonrası |
|---|---|---|
| Abone verisi, `usim` ve `isim` SQN'leri, ev ağı anahtarları (`home_key`), IMS kimlikleri | Kalıcı | Aynen |
| 5GMM bağlamı, 5G-GUTI, NAS anahtarları, NAS COUNT, UE radyo yeteneği, ses göstergesi | Bellek | Yok; UE yeniden kaydolur, gNB yeteneği yeniden yükler |
| Süren kimlik doğrulama (XRES*, K_SEAF) | Bellek | Yok; UE yeniden kaydolur |
| PDU oturumu, IP, TEID | Bellek | Yok; UE yeniden kurar |
| PCC kuralları, AF oturumları, IMS kayıt durumu (S-CSCF adı) | Bellek | Yok; üç CSCF de yeniden başlar (6.7) ve telefon yeniden IMS kaydı yapar |

**Karar:** Oturum durumu diske yazılmaz. NAS COUNT'un her mesajda kalıcı yazılması gerekirdi; aksi durumda aynı K_AMF ile sayaç başa döner; bu [33.501 §6.4.5] ile yasaktır.

### 7.4 Hata senaryoları

| Olay | Davranış | Kaynak |
|---|---|---|
| Çekirdek yeniden başladı, gNB çalışıyor | SCTP kopar, gNB yeniden bağlanıp NG Setup yapar; NG Setup önceki yapılandırmayı ve UE bağlamlarını siler | [38.413 §8.7.1] |
| UE eski 5G-GUTI ile SERVICE REQUEST | SERVICE REJECT #9; UE kendisi initial registration başlatır | [24.501 §4.4.4.3, §5.6.1.5] |
| Kaydı silinmiş, güvenlik bağlamı saklanan UE'den SERVICE REQUEST | Korumalı SERVICE REJECT #10, UE gönderdiyse PDU session status ile; UE yeni AKA olmadan kaydolur | [24.501 §5.5.2.3.1 not 1, §5.6.1.5] |
| UE eski 5G-GUTI ile initial registration | Identity Request (SUCI), kimlik doğrulama | [24.501 §5.4.3], [33.501 §6.12.4] |
| UE eski 5G-GUTI ile mobility registration | Standart yol: Identity Request (SUCI), birincil kimlik doğrulama, RINMR bitli SMC, tam mesajın işlenmesi. REGISTRATION ACCEPT'teki PDU session status tüm oturumları kapalı gösterir, UE yeniden kurar | [24.501 §4.4.4.3, §5.5.1.3.4] |
| UE eski 5G-GUTI ile periodic registration | REGISTRATION REJECT #9. **Karar; standart gereği değildir:** §4.4.4.3 burada da kimlik doğrulama ister, ama periodic kayıtta UE security capability gönderilmez ve bağlam kayıp olduğu için SMC'de geri gönderilecek değer yoktur. #9 izinli bir ret nedenidir; UE initial registration başlatır | [24.501 §4.4.4.3, §5.4.2.2, §5.5.1.3.5, §8.2.6.4] |
| gNB'nin PLMN'lerinden hiçbiri tanınmıyor | NG SETUP FAILURE, "Unknown PLMN or SNPN" | [38.413 §8.7.1.4, §9.3.1.2] |
| gNB'nin TAC'lerinden hiçbiri `tracking_areas` içinde değil | NG SETUP FAILURE, "Unspecified" (Misc); yapılandırma hatası kurulumda görünür, telefon tanımsız TAI'de ret almaz | Karar |
| Yeniden başlatmada GUTI/TEID çakışması | GUTI rastgele; TEID nesil sayacı ve yeniden başlatma damgasıyla başlar | [23.527 §4.3.2] |
| gNB yeniden başladı / SCTP koptu | İlgili UE'ler yerel olarak CM-IDLE yapılır, DL FAR=buffer | [23.502 §4.2.6] |
| gNB eski ilişkisi kapanmadan yeni ilişkiyle döndü | Yeni NG Setup kabul edilince eski ilişki kapatılır, UE'leri yerel olarak CM-IDLE yapılır, DL FAR=buffer (7.2) | [38.413 §8.7.1.1], karar |
| gNB'den GTP-U Error Indication | AN kaynakları bırakılır, DL tamponlanır, ağın başlattığı servis isteği | [23.527 §5.3.2] |
| NGAP: çözülemeyen mesaj, bilinmeyen UE kimliği | Error Indication; ilişki kapatılmaz | [38.413 §8.7.5] |
| NAS zamanlayıcısı 5. kez doldu | Yordam iptal, UE bağlamı bırakılır. T3555'te yalnız yordam iptal olur, kayıt ve bağlantı sürer [24.501 §5.4.4.6 a]; T3522'de UE'nin kaydı silinir [24.501 §5.5.2.3.5 a] | Bölüm 2.7 |
| gNB 5GSM mesajını iletemedi | **Karar:** AMF dönen mesajı yeni NAS COUNT ile bir kez yineler, N2 bilgisini yinelemez; yine dönerse `n1n2_failed(nas_not_delivered)` | [38.413 §8.6.4], karar |
| Aynı UE'den ikinci kayıt | Yeni bağlantı doğrulanınca eski NG bağlantısı bırakılır | [23.502 §4.2.6] |
| Veritabanı yazma hatası | Kimlik doğrulama başlatılmaz; UE doğrulanmışsa kayıt #22 ile reddedilir, değilse bağlantı ret gönderilmeden bırakılır (2.5); mevcut oturumlar sürer | Karar |
| UE sınırı (`max_ues`) doldu | Fazla bağlantı ret gönderilmeden bırakılır; kayıtlı UE sınırını aşan kayıt, doğrulamadan sonra #22 ile reddedilir. Kayıt yeri sınama anında ayrılır, ses denetimini bekleyen UE de sayılır | Karar |
| gNB, kurulmakta olan oturumun kaynaklarını kuramadı | PDU SESSION ESTABLISHMENT ACCEPT UE'ye iletilmemiştir: SMF #26 ile REJECT gönderir; bağlam, IP adresi ve UPF oturumu silinir. Kurulmuş oturumun kullanıcı düzlemi yeniden açılırken aynı hata gelirse oturum kalır, kullanıcı düzlemi kapalıdır | [24.501 §6.4.1.7 e] |
| gNB, kurulmuş oturumun kullanıcı düzlemini açmayı reddetti veya yanıtı kullanılamaz (varsayılan akış ya da geçerli tünel yok) | **Karar:** oturum kalır, tampon boşaltılır. Sonraki DL verisi yeni kurulumu ancak 2 s sonra başlatır; süre her retle iki katına çıkar, en çok 32 s'dir, başarılı kurulumda sıfırlanır. Beklemede gelen DL bildirimi saklanır, süre dolunca istek gider. UE'nin SERVICE REQUEST'i ve yeni akış beklemez. Bekleme olmasaydı her DL paketi gNB'nin yine reddedeceği bir kurulum başlatırdı | Karar |
| Kurulum yanıtı beklenirken N2 bağlantısı bırakıldı, DL verisi bekliyor | Tampon korunur, çünkü UPF yalnızca tamponun ilk paketini bildirir; SMF olay kuyruğundan yeniden `n1n2_transfer` çağırır, UE boştaysa paging başlar. AMF bunun için yanıtı beklenen kurulumları da `deactivate` ile bildirir (8.2) | [23.502 §4.2.6, §4.2.3.3] |
| gNB ses akışını reddetti | Yeni akışta UL PDR'si silinir, PCF'ye `FAILED_RESOURCES_ALLOCATION`; `dia` ASR gönderir, P-CSCF aramayı bitirir. EPS fallback yoktur. Süren aramanın değişikliğinde eski kural etkin kalır (1.3) | [38.413 §8.2.3.2], [24.501 §6.3.2.5], [29.214 §4.4.6.2] |
| gNB ses akışını bıraktı (Notify, `QoS Flow Released List`) | Akış UPF'den silinir, PCF'ye kayıp bildirilir ve ASR gider, UE'ye akışı silen MODIFICATION COMMAND gönderilir | [38.413 §8.2.4], [23.502 §4.3.3.2] |
| gNB oturumun tüm kaynaklarını bıraktı (Notify, `PDU Session Resource Released List`); örn. UPF'den Error Indication aldığında | **Karar:** oturum kapatılmaz (standart seçimi SMF'ye bırakır). Kullanıcı düzlemi kapalı sayılır: gNB TEID'i silinir, DL FAR=buffer, UPF oturumu yeni UL TEID ile yeniden yazılır; GBR akışlar silinir ve PCF'ye kayıp bildirilir. DL verisi veya UE'nin SERVICE REQUEST'i kaynakları yeniden kurar | [38.413 §8.2.4.2], [23.502 §4.3.4.2 adım 1d], [23.527 §5.3.3.1] |
| Arama sırasında N2 bağlantısı bırakıldı; GBR akışın **korunduğu** nedenler: `user-inactivity`, `redirection`, UE'nin yeni bağlantıdan SERVICE REQUEST veya REGISTRATION REQUEST göndermesi | AMF nedeni `update_sm_context` ile SMF'ye verir. Akış, PCC kuralı ve arama sürer; DL ses tamponlanır, UE'nin yeni bağlantısında akış PDU Session Resource Setup'ın akış listesinde yeniden kurulur. Radyo kaybından gNB'nin bekleme süresi içinde dönen telefon bu satırdadır (`ran-protocols.md` 2.12) | [23.502 §4.2.6 adım 2, 5, 6a] |
| Arama sırasında N2 bağlantısı başka nedenle bırakıldı (örn. `radio-connection-with-ue-lost`, SCTP kopması) | Akış silinir, PCF'ye kayıp bildirilir ve ASR gider; arama biter. **Karar:** silme için telefon paging'e çağrılmaz; akış "UE ile eşitlenecek" işaretlenir ve onu silen MODIFICATION COMMAND, AMF'ye `OnIdle::defer` ile verilir; AMF komutu saklar ve UE CM-CONNECTED olunca iletir (8.2) | [23.502 §4.2.6 adım 6a, §4.3.3.2 adım 3b], [23.228 §Y.2.4.0] |
| Ses akışı için T3591 5. kez doldu | Yordam iptal, oturum sürer. Kurmada akış gNB ve UPF'den kaldırılır, `FAILED_RESOURCES_ALLOCATION` bildirilir; değiştirmede eski kurala dönülür (1.3); silmede akış silinmiş sayılır: gNB'nin onayladığı silmede akış, UE'nin yanıtı beklenmeden oturumdan çıkar ve UE reddetse de geri gelmez. Üçünde de akış "UE ile eşitlenecek" işaretlenir | [24.501 §6.3.2.5] |
| `ims` oturumu kapandı veya UE kaydı silindi | Süren aramaların Rx oturumlarına ASR; SMF, `ImsDeregistration` ile S-CSCF'ye abonenin bütün IMPU'larını taşıyan RTR gönderir. P-CSCF aramayı kapatır, S-CSCF kaydı siler. 5G kaydı silinirken AMF her oturumu SMF'de bıraktığı için AMF ayrıca çağırmaz. P-CSCF'deki IPsec ilişkileri kayıt süresi dolunca silinir (en çok 3270 s, `ims.md` 2.5); havuz FIFO olduğundan (6.5) adres bu sürede başka UE'ye verilmez: 65 533 adreslik turun 3270 s'de dolması için saniyede 20'den çok yeni oturum gerekir. Sinyalleşme yolu aboneliği ve RAR kullanılmaz (`ims.md` 6.4) | [29.214 §4.4.6.1], [29.229 §6.1.9], [23.502 §4.2.2.3.2, §4.2.2.3.3], `ims.md` 2.6 |
| CSCF süreçlerinden biri öldü veya Diameter bağı koptu | Bağın kopması karşı uçtaki durumun kaybı sayılır; dönem numarası yoktur, Kamailio `Origin-State-Id` göndermez (`ims.md` 2.6). Veri oturumları sürer. PCF tüm AF oturumlarını, HSS işlevi IMS kayıtlarını siler, 5QI 1 akışları kaldırılır; `ims` oturumları açık kalır. Süreç öldüyse üç CSCF birlikte yeniden başlar (6.7). Yalnızca bağ koptuysa süreçler, kayıtları ve aramaları yaşar: PCF her AF oturumu için `session_terminated` bildirir, `dia` ASR gönderir (P-CSCF'nin bağı kapalıysa bağ dönünce) ve P-CSCF aramayı kapatır (`ims.md` 2.6). `ims.down_hold_s` dolunca yeni kayıtlarda VoPS 0 | Karar |
| Üç CSCF de yeniden bağlandı | Süreçler yeniden başladıysa telefonların IPsec ilişkileri ve kaydı, yalnızca bağ koptuysa HSS işlevindeki kayıt kaybolmuştur; telefon bunu bilmez. SMF her açık `ims` oturumunda P-CSCF kurtarması yapar: UE 0x0012 gönderdiyse P-CSCF adresini taşıyan MODIFICATION COMMAND, göndermediyse #39 "reactivation requested" ile RELEASE COMMAND. İkisinde de UE yeniden IMS kaydı yapar. | [23.380 §5.8.2.2, §5.8.2.4], [24.229 §U.2.2.1C], [24.501 §6.3.2.2, §6.3.3.2] |
| Çekirdek yeniden başladı, CSCF'ler çalışıyor | systemd üç CSCF'yi de yeniden başlatır (6.7); eski kayıt, arama ve IPsec ilişkisi kalmaz. UE oturumlarını yeniden kurar ve yeniden IMS kaydı yapar | [SYSTEMD], `ims.md` 2.6 |
| UPF thread'i durdu | Süreç hata koduyla çıkar; süreç yöneticisi yeniden başlatır | Karar |

Dış girdi (NGAP, NAS, GTP-U) hiçbir durumda `assert` veya yakalanmayan istisna ile süreci durdurmaz; tüm çözücüler `Result<T>` döndürür.

### 7.5 Yapılandırma şeması

Dosya `configs/core/core.yaml`; biçim ve denetim kuralları `platform.md` 4.7'dedir. "Zorunlu" yazan anahtarın varsayılanı yoktur; eksikse süreç başlamaz.

| Anahtar | Tip, aralık | Varsayılan | Kullanım |
|---|---|---|---|
| `plmn.mcc`, `plmn.mnc` | 3 hane; 2 veya 3 hane (metin) | Zorunlu (4.1) | GUAMI, TAI, SNN, PLMN Support List |
| `amf.name` | PrintableString, 1–150 karakter | `gstack-amf` | AMF Name [38.413 §9.3.3.21] |
| `amf.region_id` | 0–255 (8 bit) | 1 | GUAMI [38.413 §9.3.3.3] |
| `amf.set_id` | 0–1023 (10 bit) | 1 | GUAMI, 5G-S-TMSI [38.413 §9.3.3.12] |
| `amf.pointer` | 0–63 (6 bit) | 0 | GUAMI, 5G-S-TMSI [38.413 §9.3.3.19] |
| `amf.relative_capacity` | 0–255 | 255 | Relative AMF Capacity [38.413 §9.3.1.32]; tek AMF olduğundan yük dağılımını etkilemez |
| `tracking_areas[]` | TAC, 0–0xFFFFFF (3 oktet) | `[1]` | TAI list, paging, NG Setup denetimi [38.413 §9.3.3.10] |
| `slices[]` | `sst` 0–255, `sd` 24 bit (isteğe bağlı) | `[{sst: 1}]` | Slice Support List, Allowed NSSAI |
| `max_ues` | 1–32 767 | 1024 | Sinyalleşme bağlantısı ve kayıtlı UE sayısının ayrı ayrı üst sınırı (7.4). En büyük değer ⌊65 535 / 2⌋: UPF oturumları 16 bitle sayar, IMS'li telefonun iki oturumu vardır |
| `n2.address`, `n2.port` | IPv4, port | 127.0.0.1, 38412 | SCTP dinleme |
| `n3.address` | IPv4; 0.0.0.0 reddedilir | 127.0.0.1 | GTP-U soketi, UL TNL adresi (6.4) |
| `ue_mtu` | `auto` veya ≤ 1500 | `auto` | 6.6 |
| `dns[]` | IPv4, en az 1 | Zorunlu | PCO 0x000D |
| `dnns[].name`, `.sst`, `.sd` | ad; dilim | `internet`, 1, – | Kabul edilen DNN'ler |
| `dnns[].up_ciphering`, `.up_integrity` | `required` \| `preferred` \| `not_needed` | `required`, `not_needed` | UP güvenlik politikası (1.3) |
| `dnns[].tun`, `.tun_address`, `.pool` | ad, IPv4, CIDR | `internet`: `gstun0`, 10.45.0.1, 10.45.0.0/16; `ims`: `gstun1`, 10.46.0.1, 10.46.0.0/16 | 6.5 |
| `dnns[].pcscf` | IPv4, isteğe bağlı | Yok; `ims` için 10.46.0.1 | PCO 0x000C; bu alanı olan DNN, IMS DNN'idir (2.6) |
| `dnns[].dl_buffer_packets`, `.dl_buffer_ms` | tamsayı; ms veya `paging` | `internet`: 512, 5000; `ims`: 64, `paging` | 6.4 |
| `ims.enabled` | bool | `false` | Diameter dinleme, VoPS, `ims` DNN'i |
| `ims.down_hold_s` | saniye | 30 | 2.5 |
| `ims.media_types` | liste | `[audio]` | 6.8 |
| `ims.require_ipsec` | bool | `true` | Telefon IPsec ilişkisi kurmadan IMS'e kaydolamaz; P-CSCF uygular (`ims.md`). Çekirdekteki etkisi yalnızca `net.sh`'tadır: `esp4` ve `xfrm_user` zorunlu olur (6.7) |
| `ims.scscf_name` | SIP URI | `sip:127.0.0.1:5062` | UAA ve LIA'daki Server-Name; S-CSCF'nin kendi adı (`ims.md` 6.3) |
| `ims.diameter.address`, `ims.diameter.port` | IPv4, port | 127.0.0.1, 3868 | Rx ve Cx için TCP dinleme |
| `ims.diameter.idle_s` | saniye | 15 | Eşten bu süre mesaj gelmezse bağ kapatılır |
| `ims.test_address` | IPv4, isteğe bağlı | Yok; testte 10.47.0.1 | `gstun1`'in ikinci adresi (6.7) |
| `security.integrity_order`, `security.ciphering_order` | algoritma listesi | `[NIA2, NIA1]`, `[NEA2, NEA1, NEA0]` | 3.4 |
| `timers.t3512_s`, `timers.t3513_s`, … | saniye | Bölüm 2.7 | 2.7'deki her zamanlayıcı |
| `timers.voice_check_s` | saniye | 2 | 1.3 |
| `sm.backoff_s` | neden → saniye | `{26: 60, 27: 30, 38: 30, 70: 30, 82: 30}` | 2.6 |
| `upf.restart_quiet_ms` | tamsayı | 10000 | Yeniden başlatmadan sonra Error Indication gönderilmeyen süre [23.527 §4.3.2] |
| `db.path`, `db.key_file` | dosya yolu | Zorunlu | Bölüm 5 |

Alanlar arası denetimler: `tun_address` ve sabit IPv4'ler kendi DNN'inin `pool`'u içindedir; havuzlar çakışmaz, TUN adları farklıdır; `dnns[]` dilimleri `slices[]` içindedir; her TUN'un MTU'su `ue_mtu`'ya eşittir. `ims.enabled` açıksa tam bir DNN'de `pcscf` vardır ve o DNN'in `tun_address`'ine eşittir. `ims.test_address` hiçbir havuzun içinde değildir. IMS alan adı PLMN'den türetilir [23.003 §13.2], ayrı anahtarı yoktur; Diameter eşinin Origin-Realm'i ve abonelerin `home_domain`'i bununla karşılaştırılır.

UPF'nin oturum sınırı ayrı anahtar değildir: `max_ues` × `dnns[]` sayısı; 65 535'i aşarsa yapılandırma reddedilir.

NG SETUP RESPONSE bu dosyadan kurulur; zorunlu alanları AMF Name, Served GUAMI List (tek GUAMI: PLMN + region + set + pointer), Relative AMF Capacity ve PLMN Support List'tir (PLMN + `slices[]`) [38.413 §9.2.6.2]. 5G-GUTI = GUAMI + 32 bit 5G-TMSI [23.003 §2.10.1].

---

## 8. Modüller

### 8.1 Dizin yapısı

```
/src/core/
  types.h     ortak türler (8.2)
  <modül>/api.h   modülün yayımladığı arayüz (8.2); modüller birbirini yalnızca bununla görür
  app/        main, yapılandırma, başlatma/kapatma, epoll döngüsü, zamanlayıcı çarkı
  nas/        5GMM/5GSM mesaj ve IE codec'i
  security/   KDF, MILENAGE, TUAK, NAS güvenlik bağlamı, SUCI
  udm/        schema.sql, SubscriberStore (SQLite), ARPF, SIDF, abonelik verisi, HSS işlevi
  ausf/       5G-AKA
  amf/        NGAP sunucusu, 5GMM durum makinesi, GUTI, paging
  smf/        5GSM durum makinesi, IP havuzu, QoS akışı bağlama
  pcf/        medya bilgisi → PCC kuralı, oturum bağlama, olaylar
  upf/        TUN, GTP-U yolu, PDR/FAR/QER/URR, AMBR/MBR, UE'ler arası anahtarlama, tampon
  dia/        Diameter temel protokolü, Cx ve Rx sunucusu: codec, server (`ims.md` 6.5, 9)
/src/tools/subscriber/   gstack-subscriber
/scripts/host/net.sh     ağ hazırlığı (6.7)
/configs/kamailio/, /scripts/ims/   IMS sunucusu (`ims.md` 6)
```

gNB ile ortak olan ve başka belgede yeri belirlenen bileşenler: NGAP ASN.1 kodu, GTP-U başlık codec'i, SCTP sarmalayıcı, AES-CTR/CMAC/SNOW 3G çekirdekleri (`crypto`), log, `Result`, halka tampon. Çekirdek ağ kodu bunları kopyalamaz, `platform.md` ve `ran-protocols.md`'nin verdiği ortak kütüphaneyi bağlar.

### 8.2 İç arayüzler

Aşağıdaki blok, modüller arası başlıkların tamamıdır; `// =====` satırı dosya adını verir. NAS mesaj türleri burada değildir: 2.1 ve 2.2'ye göre `nas/` içindedir, yalnızca `amf` ve `smf` kullanır. Her başlık tek başına, blok bütün olarak ve her arayüzün sahte gerçeklemesi uyarısız derlenir: `g++ -std=c++20 -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wnon-virtual-dtor -Woverloaded-virtual -Werror -fsyntax-only` (g++ 11.4.0; `Result`, `Errc` ve `StaticVector`, `platform.md` 4'teki tanımlarıyla; `Key128`, `Key256` ve `SecretBytes`, `src/common/crypto/secret.h`'den).

```cpp
// ===== src/core/types.h
#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>
#include "common/crypto/secret.h"
#include "common/result.h"
#include "common/types.h"

namespace gstack::core {

template <class Tag, class T> struct Id {                      // karışmayan kimlik türü
  T value{};
  friend constexpr bool operator==(const Id&, const Id&) = default;
};
using Bytes     = std::vector<uint8_t>;                        // sahipli oktet dizisi; yalnızca kontrol düzleminde
using BytesView = std::span<const uint8_t>;                    // yalnızca çağrı süresince geçerli
using Key128    = crypto::Key128;                              // yok olurken silinir; == sabit zamanlı
using Key256    = crypto::Key256;

template <size_t N> class SecretBuffer {                       // en çok N oktetlik gizli değer (K, OPc, RES); Key128 gibi silinir
 public:
  [[nodiscard]] bool assign(BytesView octets) noexcept {       // false: N'den uzun, değer değişmez
    if (octets.size() > N) { return false; }
    std::copy(octets.begin(), octets.end(), octets_.data());
    resize(octets.size());
    return true;
  }
  void resize(size_t size) noexcept {                          // yeni oktetler 0
    GSTACK_ASSERT(size <= N);
    if (size < size_) { crypto::secure_zero(octets_.data() + size, size_ - size); }
    size_ = size;
  }
  size_t size() const noexcept { return size_; }
  std::span<uint8_t> bytes() noexcept { return {octets_.data(), size_}; }
  BytesView bytes() const noexcept { return {octets_.data(), size_}; }
  friend bool operator==(const SecretBuffer& a, const SecretBuffer& b) noexcept {
    return crypto::ct_equal(a.bytes(), b.bytes());
  }
 private:
  crypto::SecretBytes<N> octets_;
  size_t size_ = 0;
};

class EventQueue {                                             // core-ctrl'in olay kuyruğu; sahibi app
 public:
  virtual ~EventQueue() = default;
  virtual void post(std::function<void()> event) = 0;          // çağrı kuralları aşağıda; olay kullandığı her değerin sahibidir
};

struct Supi {                                                  // IMSI rakamları, 6–15 hane
  std::string imsi;
  friend bool operator==(const Supi&, const Supi&) = default;
};
struct PlmnId {                                                // mcc 3, mnc 2 veya 3 hane
  std::string mcc, mnc;
  friend bool operator==(const PlmnId&, const PlmnId&) = default;
};
struct Suci {                                                  // [23.003 §2.2B]
  PlmnId      home;
  std::string routing_indicator;                               // 1–4 hane
  uint8_t     scheme = 0;                                      // 0 null, 1 Profil A, 2 Profil B
  uint8_t     key_id = 0;
  Bytes       output;                                          // null-scheme'de MSIN rakamları (BCD)
};
using SuciOrSupi = std::variant<Suci, Supi>;

struct SNssai {
  static constexpr uint32_t kNoSd = 0xFFFFFF;
  uint8_t  sst = 1;
  uint32_t sd  = kNoSd;
  friend constexpr bool operator==(const SNssai&, const SNssai&) = default;
};
struct PduSessionKey {
  Supi    supi;
  uint8_t pdu_session_id = 0;                                  // 1–15
  friend bool operator==(const PduSessionKey&, const PduSessionKey&) = default;
};

struct Ipv4 {                                                  // ana makine sırası; 0: herhangi
  uint32_t addr = 0;
  friend constexpr bool operator==(const Ipv4&, const Ipv4&) = default;
};
struct GtpTunnel { Ipv4 address; uint32_t teid = 0; };
struct BitRates  { uint64_t dl = 0, ul = 0; };                 // bit/s

using Qfi = uint8_t;                                           // 1–63
struct Arp { uint8_t priority = 15; bool can_preempt = false, preemptable = false; };
struct GbrRates { BitRates gfbr, mfbr; };
struct QosFlow {
  Qfi     qfi = 0;
  uint8_t five_qi = 9;
  Arp     arp;
  std::optional<GbrRates> gbr;                                 // GBR akışta zorunlu
};

enum class PduSessionType : uint8_t { ipv4 = 1, ipv6 = 2, ipv4v6 = 3, unstructured = 4, ethernet = 5 };  // NAS kodu
enum class UpSecurityPolicy : uint8_t { required, preferred, not_needed };                              // SQL ile aynı sıra
struct UpSecurity { UpSecurityPolicy integrity = UpSecurityPolicy::not_needed, ciphering = UpSecurityPolicy::required; };

enum class Direction : uint8_t { ul, dl };
struct SdfFilter {                                             // UE'ye göre; 0 olan alan süzülmez
  Ipv4     remote_ip;
  uint8_t  protocol = 0;                                       // 17: UDP
  uint16_t remote_port = 0;                                    // yalnızca UL
  uint16_t local_port = 0;                                     // yalnızca DL
};

struct Rand { std::array<uint8_t, 16> v{}; };
struct Auts { std::array<uint8_t, 14> v{}; };                  // SQN_MS ⊕ AK* || MAC-S
struct Autn { std::array<uint8_t, 16> v{}; };                  // SQN ⊕ AK || AMF || MAC-A
struct ResyncInfo { Rand rand; Auts auts; };

}  // namespace gstack::core

// ===== src/core/security/api.h
#pragma once
#include <memory>
#include "core/types.h"

namespace gstack::core {

using Sqn      = uint64_t;                                     // 48 bit: SEQ || IND
using AmfField = uint16_t;                                     // bit 0 (en yüksek değerli): ayırma biti
struct AkaVector {
  std::array<uint8_t, 8> mac_a{};
  crypto::SecretBytes<6> ak;
  SecretBuffer<16> res;                                        // 4, 8 veya 16 oktet
  Key128 ck, ik;
};
struct ResyncResult { Sqn sqn_ms = 0; bool mac_s_valid = false; };           // karar 3.3'te: aralık, sonra MAC-S

class AkaAlgorithm {                                           // Milenage, Tuak
 public:
  virtual ~AkaAlgorithm() = default;
  virtual AkaVector generate(const Rand&, Sqn, AmfField) const = 0;          // f1–f5
  virtual ResyncResult resync(const Rand&, const Auts&) const = 0;           // f1*, f5*
};
enum class AkaKind : uint8_t { milenage, tuak };
struct AkaKeys {
  AkaKind kind = AkaKind::milenage;
  SecretBuffer<32> k, opc;                                     // K 16/32, OPc 16 veya TOPc 32 oktet
  uint8_t tuak_iterations = 1, res_len = 8;
};
Result<std::unique_ptr<AkaAlgorithm>> make_aka(const AkaKeys&);

struct HomeNetworkKey { uint8_t key_id = 0, scheme = 0; Key256 private_key; };
Result<Supi> deconceal(const Suci&, std::span<const HomeNetworkKey>);        // SIDF; hatalar: tablo

// Anahtar ağacı (3.2); snn: "5G:mnc….mcc….3gppnetwork.org"
Key256 derive_kausf(const Key128& ck, const Key128& ik, std::string_view snn, std::span<const uint8_t, 6> sqn_xor_ak);
Key128 derive_res_star(const Key128& ck, const Key128& ik, std::string_view snn, const Rand&, BytesView res);
Key128 derive_hres_star(const Rand&, const Key128& res_star);
Key256 derive_kseaf(const Key256& kausf, std::string_view snn);
Key256 derive_kamf(const Key256& kseaf, const Supi&, uint16_t abba);

enum class CipherAlg    : uint8_t { nea0 = 0, nea1 = 1, nea2 = 2 };          // NAS kodu
enum class IntegrityAlg : uint8_t { nia0 = 0, nia1 = 1, nia2 = 2 };
enum class SecurityHeader : uint8_t { plain = 0, integrity = 1, integrity_ciphered = 2,
                                      integrity_new_context = 3, integrity_ciphered_new_context = 4 };
struct NasPduBuffer {                                          // düz mesaj kHeadroom'dan başlar; protect başlığı öne yazar; tek kullanımlık
  static constexpr size_t kHeadroom = 7;                       // EPD, başlık tipi, MAC, SQN
  Bytes data = Bytes(kHeadroom);
};
struct UnprotectedNas {
  BytesView      plain;                                        // girişin içini gösterir
  SecurityHeader header = SecurityHeader::plain;
  bool           integrity_verified = false;                   // false iken kabul edilen mesajlar: 2.4
  uint32_t       ul_count = 0;
};
Result<UnprotectedNas> open_unverified(std::span<uint8_t> pdu); // bağlamsız: yalnız başlık; şifreliyse plain şifreli kalır
class NasSecurityContext {                                     // yalnız taşınır; sayaçlar 0'dan başlar (2.4)
 public:
  NasSecurityContext(uint8_t ngksi, const Key256& kamf, IntegrityAlg, CipherAlg);
  NasSecurityContext(NasSecurityContext&&) noexcept;
  NasSecurityContext& operator=(NasSecurityContext&&) noexcept;
  ~NasSecurityContext();
  Result<BytesView> protect(NasPduBuffer&, SecurityHeader);    // DL COUNT'u artırır
  Result<UnprotectedNas> unprotect(std::span<uint8_t> pdu);    // MAC, tekrar denetimi, yerinde çözme; Error: bozuk biçim
  Bytes decipher_container(BytesView value, uint32_t ul_count) const;        // NAS message container (2.4); dıştaki mesajın COUNT'u
  Key256 derive_kgnb(uint32_t ul_nas_count) const;             // son SECURITY MODE COMPLETE'in, yoksa bağlantıyı başlatan mesajın ul_count'u (3.2)
  uint8_t      ngksi() const noexcept;
  IntegrityAlg integrity() const noexcept;
  CipherAlg    ciphering() const noexcept;
  uint32_t     last_ul_count() const noexcept;                 // kabul edilen son mesaj; K_gNB için değil
  bool         needs_rekey() const noexcept;                   // sayaç taşmasına yakın
 private:
  struct State;                                                // K_AMF, K_NASenc, K_NASint, algoritmalar, UL/DL COUNT (24 bit)
  std::unique_ptr<State> state_;
};

}  // namespace gstack::core

// ===== src/core/udm/api.h
#pragma once
#include "core/types.h"

namespace gstack::core {

struct HomeAuthVector { Supi supi; Rand rand; Autn autn; Key128 xres_star; Key256 kausf; };
struct SubscribedNssai { SNssai snssai; bool is_default = false; };
struct AmSubscription {
  BitRates ue_ambr;
  std::vector<SubscribedNssai> nssai;
  bool blocked = false;
  bool ims_enabled = false;                                    // IMS kaydı ve IMS DNN'li oturum satırı (4.4)
};
struct SmSubscription {
  std::string    dnn;                                          // istek DNN'siz geldiyse varsayılan DNN
  PduSessionType type = PduSessionType::ipv4;
  BitRates       session_ambr;
  uint8_t        five_qi = 9;
  Arp            arp;
  std::optional<UpSecurityPolicy> integrity, ciphering;        // boş: (DNN, S-NSSAI) yapılandırması
  std::optional<Ipv4> static_ipv4;
};
class Udm {                                                    // Nudm_UEAuthentication, Nudm_SDM
 public:
  virtual ~Udm() = default;
  virtual Result<HomeAuthVector> get_auth_vector(const SuciOrSupi&, std::string_view snn,
                                                 const std::optional<ResyncInfo>&) = 0;  // SQN kalıcı yazılmadan dönmez; hatalar: tablo
  virtual Result<AmSubscription> am_data(const Supi&) = 0;
  virtual Result<SmSubscription> sm_data(const Supi&, const SNssai&, std::string_view dnn) = 0;
                                                               // not_found: DNN yok (#27); unsupported: başka dilimde (#70)
};

struct Impi { std::string value; friend bool operator==(const Impi&, const Impi&) = default; };
struct Impu { std::string uri;   friend bool operator==(const Impu&, const Impu&) = default; };  // "sip:…" veya "tel:…"
struct ScscfInfo { std::string name; bool registered = false; };             // name: ims.scscf_name; MAR'a kadar boş, yani atanmış S-CSCF yok
struct ImsAuthVector { Rand rand; Autn autn; SecretBuffer<16> xres; Key128 ck, ik; };  // ikili
struct ImsPublicIdentity { Impu impu; bool barred = false; };                // barred: BarringIndication = 1
struct ImsProfile {                                            // tek örtük kayıt kümesi
  Impi impi;
  std::vector<ImsPublicIdentity> identities;                   // sıra anlamlı: ilk eleman varsayılan IMPU, yasaklılar sonda
};
enum class ServerAssignment : uint8_t {                        // Server-Assignment-Type [29.229 §6.3.15]
  no_assignment = 0, registration = 1, re_registration = 2, unregistered_user = 3,
  timeout_deregistration = 4, user_deregistration = 5, administrative_deregistration = 8,
  authentication_failure = 9, authentication_timeout = 10
};
class ImsSubscriberData {                                      // Nhss_Ims*; HSS işlevi, çağıran: dia
 public:                                                       // hatalar: tablo
  virtual ~ImsSubscriberData() = default;
  virtual Result<ScscfInfo> authorize(const Impi&, const Impu&, std::string_view visited_network) = 0;      // UAR; name boş → 2001, dolu → 2002
  virtual Result<ImsAuthVector> auth_vector(const Impi&, const Impu&, const std::optional<ResyncInfo>&) = 0;  // MAR; S-CSCF adı burada atanır
  virtual Result<ImsProfile> assign_scscf(const Impi&, const Impu&, std::string_view scscf_name,
                                          ServerAssignment) = 0;             // SAR; 4, 5 ve 8'de kayıt ve ad silinir
  virtual Result<ScscfInfo> locate(const Impu&) = 0;                         // LIR; registered = false → 5003
  virtual std::optional<ImsProfile> withdraw(const Supi&) = 0;               // RTR için: kayıtlıysa profil, kayıt silinir
};

}  // namespace gstack::core

// ===== src/core/ausf/api.h
#pragma once
#include "core/types.h"

namespace gstack::core {

using AuthCtxId = Id<struct AuthCtxTag, uint32_t>;
struct SeAuthVector  { AuthCtxId ctx; Rand rand; Autn autn; Key128 hxres_star; };
struct AuthConfirmed { Supi supi; Key256 kseaf; };
enum class AbandonReason : uint8_t {
  mac_failure,                                                 // #20; SUPI'yi AUSF loglar, AMF henüz bilmez (2.5)
  non_5g_authentication,                                       // #26
  synch_failure,                                               // #21
  wrong_response,                                              // HRES* ≠ HXRES*
  timeout,                                                     // T3560
  connection_lost
};
class Ausf {                                                   // Nausf_UEAuthentication
 public:
  virtual ~Ausf() = default;
  virtual Result<SeAuthVector> authenticate(const SuciOrSupi&, std::string_view snn,
                                            const std::optional<ResyncInfo>&) = 0;
  virtual Result<AuthConfirmed> confirm(AuthCtxId, const Key128& res_star) = 0;   // bağlam her sonuçta biter
  virtual void abandon(AuthCtxId, AbandonReason) = 0;          // bilinmeyen bağlam yok sayılır
};

}  // namespace gstack::core

// ===== src/core/smf/api.h
#pragma once
#include "core/types.h"

namespace gstack::core {

struct NgapCause { uint8_t group = 0, value = 0; };            // [38.413 §9.3.1.2]; group: CHOICE sırası
struct FailedFlow { Qfi qfi = 0; NgapCause cause; };
using FlowList   = StaticVector<Qfi, 8>;                       // gNB'den gelir: try_push_back ile doldurulur, sığmayan ileti reddedilir
using FailedList = StaticVector<FailedFlow, 8>;

enum class MaxIntegrityRate : uint8_t { kbps_64, max_ue_rate };              // [38.413 §9.3.1.103]
struct IntegrityRates { MaxIntegrityRate ul = MaxIntegrityRate::kbps_64, dl = MaxIntegrityRate::kbps_64; };

// N2 SM bilgisi: ASN.1 değil; NGAP kodlaması yalnızca amf/ngap'tedir
struct N2SetupRequest   { GtpTunnel ul; SNssai snssai; PduSessionType type = PduSessionType::ipv4; BitRates session_ambr;
                          UpSecurity security; IntegrityRates max_integrity; std::vector<QosFlow> flows; };
struct N2ModifyRequest  { std::optional<BitRates> session_ambr; std::vector<QosFlow> add_or_modify; FailedList release; };
struct N2ReleaseCommand { NgapCause cause; };
using N2SmRequest = std::variant<N2SetupRequest, N2ModifyRequest, N2ReleaseCommand>;             // SMF → gNB

struct N2SetupResponse   { GtpTunnel dl; FlowList accepted; FailedList failed; };
struct N2SetupFailure    { NgapCause cause; };                 // kurulurken: yanıt REJECT (#26) ve released [24.501 §6.4.1.7 e]
struct N2ModifyResponse  { std::optional<GtpTunnel> dl; FlowList accepted; FailedList failed; };
struct N2ModifyFailure   { NgapCause cause; };                 // NAS komutu UE'ye iletilmedi (1.3)
struct N2ReleaseResponse {};
struct N2Notify          { FailedList released; };             // akışları gNB bıraktı
struct N2NotifyReleased  { NgapCause cause; };                 // oturumun kaynaklarını gNB bıraktı (7.4)
using N2SmReport = std::variant<N2SetupResponse, N2SetupFailure, N2ModifyResponse, N2ModifyFailure, N2ReleaseResponse,
                                N2Notify, N2NotifyReleased>;   // gNB → SMF

using SmContextRef = Id<struct SmContextTag, uint32_t>;
enum class RequestType : uint8_t { initial = 1, existing = 2 };                                  // NAS kodu
enum class UpAction : uint8_t { none, activate, deactivate };
enum class AnReleaseCause : uint8_t { user_inactivity, redirection, new_nas_connection, other };  // ilk üçü GBR akışı korur (7.4)
enum class SmReleaseCause : uint8_t { ue_deregistered, implicit_deregistration, not_in_ue_status, replaced };
enum class N1N2Failure : uint8_t { paging_no_response, nas_not_delivered };

struct CreateSmContext {
  PduSessionKey key;
  SNssai        snssai;
  std::string   dnn;                                           // boş: abonedeki varsayılan
  RequestType   request_type = RequestType::initial;
  BytesView     n1;                                            // PDU SESSION ESTABLISHMENT REQUEST
};
struct UpdateSmContext {                                       // yalnızca dolu alanlar işlenir
  BytesView n1;
  std::optional<N2SmReport> n2;
  UpAction up = UpAction::none;
  AnReleaseCause release_cause = AnReleaseCause::other;        // up = deactivate iken
};
struct SmResponse {                                            // AMF gönderir; servis isteğinde oturumları birleştirir
  std::optional<Bytes> n1;
  std::optional<N2SmRequest> n2;                               // activate sonrası boş: kullanıcı düzlemi açılmaz
  bool released = false;                                       // bağlam silindi, SmContextRef geçersiz
};
struct CreateSmResponse { std::optional<SmContextRef> ref; SmResponse response; };   // ref yok: n1 REJECT, 5GSM STATUS ya da boş
class Smf {                                                    // Nsmf_PDUSession; çağıran: AMF
 public:
  virtual ~Smf() = default;
  virtual CreateSmResponse create_sm_context(const CreateSmContext&) = 0;
  virtual SmResponse update_sm_context(SmContextRef, const UpdateSmContext&) = 0;
  virtual void release_sm_context(SmContextRef, SmReleaseCause) = 0;         // UE'ye mesaj göndermez
  virtual void n1n2_failed(SmContextRef, N1N2Failure) = 0;
};

}  // namespace gstack::core

// ===== src/core/amf/api.h
#pragma once
#include "core/smf/api.h"

namespace gstack::core {

enum class OnIdle : uint8_t { page, defer };                   // defer: N1, UE bağlanınca iletilir; ses akışını silerken (7.4)
enum class N1N2Status : uint8_t { sent, paging, deferred, not_reachable };
struct N1N2Message {
  PduSessionKey key;
  std::optional<Bytes> n1;                                     // 5GSM mesajı; boştaki UE için AMF saklar
  std::optional<N2SmRequest> n2;                               // saklanmaz, UE bağlanınca SMF'den yeniden istenir (update, activate)
  OnIdle on_idle = OnIdle::page;
};
class AmfN1N2 {                                                // Namf_Communication; çağıran: SMF
 public:
  virtual ~AmfN1N2() = default;
  virtual N1N2Status n1n2_transfer(N1N2Message) = 0;
  virtual void sm_context_released(const PduSessionKey&, SmContextRef) = 0;  // SMF'nin kendi bıraktığı oturum (SMContextStatusNotify)
};

}  // namespace gstack::core

// ===== src/core/pcf/api.h
#pragma once
#include "core/types.h"

namespace gstack::core {

using AppSessionId = Id<struct AppSessionTag, uint32_t>;       // dia, Diameter Session-Id ile eşler
enum class MediaType : uint8_t { audio = 0, video = 1, data = 2, application = 3, control = 4, text = 5, message = 6,
                                 other = 7 };                  // Media-Type AVP kodu [29.214 §5.3.19]; yalnız other orada 0xFFFFFFFF'tir
struct CodecData {                                             // [29.214 §5.3.7]; hız, yön ve RTCP bundan türetilir (6.8)
  bool from_ue = false;                                        // yalnız etiket ("uplink"); PCF kullanmaz, SDP'nin sahibini porttan bulur (6.8)
  bool is_answer = false;
  std::string sdp;                                             // m=, a=, b= satırları
};
struct FlowDescription {                                       // IPFilterRule
  Direction direction = Direction::ul;
  uint8_t   protocol = 17;
  Ipv4      src, dst;
  uint16_t  src_port = 0, dst_port = 0;                        // src_port süzgece konmaz
};
struct MediaSubComponent { uint32_t flow_number = 0; std::vector<FlowDescription> flows; };
struct MediaComponent {
  uint32_t  number = 0;                                        // m= satırının sırası
  MediaType type = MediaType::audio;
  std::vector<CodecData> codec_data;
  std::vector<MediaSubComponent> sub_components;               // Kamailio: tek eleman; RTP ve RTCP birlikte, dört FlowDescription
  std::optional<uint32_t> rs_bps, rr_bps;                      // RS/RR-Bandwidth; SDP'de b=RS, b=RR yoksa kullanılır
};
struct AfSession { Ipv4 ue_ip; std::string af_application_id; std::vector<MediaComponent> media; };

enum class AfEvent : uint8_t {
  resources_allocated,                                         // dışarı mesaj yok
  modification_failed,                                         // eski kural etkin; dışarı mesaj yok (1.3)
  allocation_failed,                                           // ASR, INSUFFICIENT_BEARER_RESOURCES
  resources_lost,                                              // ASR, BEARER_RELEASED
  session_terminated                                           // IMS oturumu kapandı veya link_lost; ASR, BEARER_RELEASED
};
class AfEventSink {                                            // PCF → dia
 public:
  virtual ~AfEventSink() = default;
  virtual void on_af_event(AppSessionId, AfEvent) = 0;
};
class PolicyAuthorization {                                    // Npcf_PolicyAuthorization; çağıran: dia
 public:                                                       // not_found → 5065, permission_denied → 5063, parse_error → 5061
  virtual ~PolicyAuthorization() = default;
  virtual Result<AppSessionId> create(const AfSession&) = 0;   // oturum bağlanınca döner, gNB'yi beklemez
  virtual Result<void> update(AppSessionId, const AfSession&) = 0;
  virtual void remove(AppSessionId) = 0;                       // bilinmeyen kimlik yok sayılır
  virtual void set_event_sink(AfEventSink*) = 0;
};

using PccRuleId = Id<struct PccRuleTag, uint32_t>;
struct GateStatus { bool ul_open = true, dl_open = true; };
struct PccRule {                                               // RTP ve RTCP ayrı kural; rtcp-mux'ta tek kural
  PccRuleId  id;
  uint8_t    precedence = 0;                                   // oturumda tekildir; NAS ve UPF'de aynı değer
  uint8_t    five_qi = 1;
  Arp        arp;
  BitRates   gbr, mbr;
  GateStatus gate;
  SdfFilter  ul, dl;
};
struct PccRuleDelta { std::vector<PccRule> install; std::vector<PccRuleId> remove; };   // install: yeni veya aynı id'yi değiştirir
enum class RuleOutcome : uint8_t { allocated, allocation_failed, modification_failed, lost };
struct RuleReport { std::vector<PccRuleId> rules; RuleOutcome outcome = RuleOutcome::allocated; };
struct SmPolicyContext { std::string dnn; SNssai snssai; Ipv4 ue_ip; };
class SmPolicyControl {                                        // Npcf_SMPolicyControl; SMF → PCF
 public:
  virtual ~SmPolicyControl() = default;
  virtual void session_established(const PduSessionKey&, const SmPolicyContext&) = 0;   // oturum bağlama kaydı
  virtual void rule_report(const PduSessionKey&, const RuleReport&) = 0;
  virtual void session_released(const PduSessionKey&) = 0;     // süren AF oturumlarına session_terminated
};
class SmPolicySink {                                           // Npcf_SMPolicyControl_UpdateNotify; PCF → SMF
 public:
  virtual ~SmPolicySink() = default;
  virtual void apply_rules(const PduSessionKey&, const PccRuleDelta&) = 0;   // sonuç rule_report ile döner
};

}  // namespace gstack::core

// ===== src/core/dia/api.h
#pragma once
#include "core/types.h"

namespace gstack::core {

enum class ImsState : uint8_t {
  link_lost,                                                   // üç eşten birinin bağı koptu: karşı uçtaki durum kayıp
  down,                                                        // link_lost'tan ims.down_hold_s sonra ve açılışta
  up                                                           // üç eşin CER/CEA'sı tamam
};
class ImsStateSink {                                           // uygulayan: AMF, SMF, PCF, HSS işlevi (7.4)
 public:
  virtual ~ImsStateSink() = default;
  virtual void on_ims_state(ImsState) = 0;
};
enum class DeregReason : uint8_t { ims_session_released, ue_deregistered };  // Reason-Code 0; Reason-Info metni
class ImsDeregistration {                                      // Cx RTR; çağıran: yalnızca SMF, ims oturumu silinirken
 public:
  virtual ~ImsDeregistration() = default;
  virtual void deregister(const Supi&, DeregReason) = 0;       // tüm IMPU'lar, tek RTR; IMS kaydı yoksa mesaj yok
};

}  // namespace gstack::core

// ===== src/core/upf/api.h
#pragma once
#include "core/types.h"

namespace gstack::core {

using UpSessionId = Id<struct UpSessionTag, uint32_t>;
struct Pdr {
  uint16_t  id = 0;                                            // oturum içinde tekil
  uint8_t   precedence = 255;                                  // küçük olan önce denenir
  Direction direction = Direction::ul;
  Qfi       qfi = 0;                                           // UL: beklenen, DL: işaretlenen
  SdfFilter filter;                                            // tümü 0: eşleşir
  uint16_t  qer_id = 0;                                        // zorunlu; 0: atanmamış, hata
};
struct Qer {
  uint16_t id = 0;                                             // 1'den başlar
  bool     session_ambr = false;                               // non-GBR: oturum kovası
  std::optional<BitRates> mbr;                                 // SDF, iki yön
  std::optional<uint64_t> mfbr_dl;                             // aynı QFI'li QER'lerde ortak kova
  bool     ul_open = true, dl_open = true;
};
enum class DlAction : uint8_t { forward, buffer, drop };
struct DlForwarding { DlAction action = DlAction::buffer; GtpTunnel gnb; };  // FAR; gnb yalnızca forward'da
struct SessionRules {
  uint8_t  dnn_index = 0;                                      // dnns[] sırası: TUN ve UE IP tablosu
  Ipv4     ue_ip;
  BitRates session_ambr;
  std::vector<Pdr> pdrs;
  std::vector<Qer> qers;
  DlForwarding dl;
};
struct RuleUpdate {                                            // tek komut olarak, bölünmeden uygulanır
  std::optional<BitRates> session_ambr;
  std::vector<Pdr> put_pdrs;                                   // yeni veya aynı id'yi değiştirir
  std::vector<Qer> put_qers;
  std::vector<uint16_t> remove_pdrs, remove_qers;
  std::optional<DlForwarding> dl;                              // forward: tampon sırayla boşaltılır
  bool new_ul_teid = false;                                    // 7.4: gNB oturumun kaynaklarını bıraktı
  bool drop_buffer = false;
};
struct UpSessionInfo { UpSessionId id; GtpTunnel cn; };        // UL TEID, n3.address
struct UsageCounters { uint64_t ul_packets = 0, ul_bytes = 0, dl_packets = 0, dl_bytes = 0, dropped = 0; };
class UpReportSink {                                           // çağıran thread: core-ctrl
 public:
  virtual ~UpReportSink() = default;
  virtual void on_downlink_data(UpSessionId, Qfi) = 0;         // tamponun ilk paketi
  virtual void on_error_indication(UpSessionId) = 0;           // gNB TEID'i tanımıyor
};
class UserPlane {                                              // N4 oturum modeli; çağıran: SMF, core-ctrl'de
 public:
  virtual ~UserPlane() = default;
  virtual Result<UpSessionInfo> establish(const SessionRules&) = 0;          // no_resource: TEID veya oturum yeri yok
  virtual Result<UpSessionInfo> modify(UpSessionId, const RuleUpdate&) = 0;
  virtual void release(UpSessionId) = 0;
  virtual UsageCounters usage(UpSessionId) const = 0;
  virtual void set_report_sink(UpReportSink*) = 0;
};

}  // namespace gstack::core
```

**Çağrı kuralları:**

- Bütün arayüzler `core-ctrl`'de, eşzamanlı ve kilitsiz çağrılır. `BytesView` ve `std::span` girdileri yalnızca çağrı süresince geçerlidir.
- **Karar (olay kuyruğu):** Sonuç taşıyan sekiz bildirim çağıranın yığınında çalışmaz. Bildirimi **üreten** taraf, çağrıyı `EventQueue::post` ile kuyruğa koyar: PCF `on_af_event`; SMF `rule_report`, `sm_context_released`, `deregister`; AMF `n1n2_failed`; `dia` `on_ims_state`; UPF'nin `core-ctrl` tarafı `on_downlink_data`, `on_error_indication`. Aksi durumda, örneğin `create` dönmeden aynı oturumun `allocation_failed` olayı gelebilirdi. Diğer çağrılar doğrudandır.
  - Olaylar, süren çağrı döndükten sonra, konuldukları sırayla ve sonraki `epoll` olayından önce çalışır; olayların koyduğu olaylar da aynı boşaltmada çalışır.
  - Olay, kullandığı değerlerin kopyasını taşır; `BytesView` ve başvuru taşımaz.
  - Olay beklerken nesne silinmiş olabilir: alan taraf tanımadığı kimliği yok sayar.
  - Kuyruğu `app` gerçekler ve modüllerin kurucularına verir.
- Gizli değerler `Key128`, `Key256`, `SecretBuffer` türündedir: yok olurken silinir, sabit zamanda karşılaştırılır. `Bytes`'a, `std::string`'e ve loga kopyalanmaz.
- `AUSF` bağlamı: bir NAS bağlantısında en çok bir bağlam açıktır. AMF yeni `authenticate`'ten önce, `ResyncInfo`'lu olan dahil, eskisini nedeniyle birlikte `abandon` ile bırakır. #71'de aynı sınama yeni ngKSI ile gönderilir [24.501 §5.4.1.3.7 e], bağlam kalır. `confirm` bağlamı her sonuçta bitirir. Bağlamın anahtarı `AuthCtxId`'dir; aynı SUPI'nin başka bağlantılardaki bağlamları etkilenmez. **Karar:** SUPI başına sınır yoktur: SUCI ve 5G-GUTI açık havada yinelenebildiğinden böyle bir sınır, gerçek telefonun kaydını başkasının bitirmesine izin verir. [29.509 §5.2.2.2.2]'deki tek alt kaynak kuralı N12'ye aittir, gStack'te N12 yoktur (0.1). Toplam sınır AMF'nin bağlantı sınırıdır (`max_ues`, 7.5); aşılırsa UDM'ye sorulmadan `no_resource` döner. Ömür 15 × T3560'tan uzundur: AMF aynı sınamayı #71 yüzünden en çok 3 kez verir ve her birinde T3560'ın 5 dolmasını bekler (2.7).
- `NasPduBuffer` tek `protect` içindir: şifreleme yerindedir ve yeniden gönderilen mesaj yeni COUNT alır. `open_unverified`'da `integrity_verified` = `false`, `ul_count` = 0'dır.
- SMF'nin `n1` ve `n2` yanıtlarını AMF gönderir. Servis isteğinde AMF birden çok oturumun `N2SetupRequest`'ini tek Initial Context Setup Request'te birleştirir [23.502 §4.2.3.2].
- `activate` yanıtında `n2` boşsa SMF kullanıcı düzlemini açmıyordur: AMF kaynak kurmaz; oturumu UE istediyse `PDU session reactivation result`'ta biti 1 yapar [24.501 §9.11.3.42]. `released` da doğruysa oturum bitmiştir.
- Aynı `PduSessionKey` için ikinci `create_sm_context`'ten önce AMF eski bağlamı `release_sm_context(replaced)` ile bırakır; oturum, UE'nin yeni isteğiyle yerel olarak bırakılmış olur [24.501 §6.4.1.7 c]. UE bağlıyken biten oturumun gNB'deki kaynaklarını AMF, NAS'sız PDU Session Resource Release Command ile bırakır; gNB aynı oturum kimliğiyle yeni kuruluma ancak yanıtından sonra hazırdır [38.413 §8.2.2.2], AMF yeni oturumun N2 isteklerini o zamana kadar bekletir. SMF bu Release için `n2` vermez: `replaced` SMF'den mesaj doğurmaz, komutu yeni kurulumdan önce AMF kendisi gönderir. Aynısı UE'nin PDU session status'ünde olmayan oturum ve canlı bağlantıdan gelen initial registration için de geçerlidir. `sm_context_released`, anahtarın yanında `SmContextRef` de taşır: olay kuyruktayken UE aynı oturum kimliğini yeniden kurmuş olabilir. Aynı nedenle eski bağlamın geciken N2 yanıtı (Setup, Modify, Release Response) yeni `SmContextRef`'e verilmez; AMF onu atar.
- AN bırakılınca AMF, UE'nin **her** oturumu için `update_sm_context(deactivate)` çağırır; gNB'nin listelemediği ve kurulum yanıtı beklenen oturumlar da buna girer. Çağrı gelmezse SMF yanıtı beklemeyi sürdürür, DL verisi tamponda kalır ve UE çağrılmaz (7.4).
- `create_sm_context` `ref` döndürmediyse oturum yoktur; `response.n1` REJECT, 5GSM STATUS ya da boş olabilir (mesaj doğru bir PDU SESSION ESTABLISHMENT REQUEST değilse, 2.2). AMF doluysa iletir.
- SMF, gNB'nin bir oturumdaki değiştirmeleri istek sırasıyla yanıtladığını varsayar: UE'nin reddiyle biten değiştirmenin geciken N2 yanıtı o değiştirmeye sayılır, sonrakinin yanıtı olmaz; tünel kapanınca beklenen yanıt kalmaz.
- **Yanıtsız N2 isteği (karar):** oturum taşıyan bir istek 12 s yanıtsız kalırsa AMF'nin N2 sunucusu (`amf/ngap`) her oturumunun raporunu kendisi üretir: Setup'ta `N2SetupFailure`, Modify'da `N2ModifyFailure`, Release'te `N2ReleaseResponse`; oturum taşıyan Initial Context Setup başarısız sayılır, oturumsuzunun süresi yoktur (1.3). NGAP bu yordamlara süre tanımlamaz [38.413 §9.6]. Süre olmasaydı AMF, bırakılması yanıtsız kalan PDU session ID'nin yeni isteklerini bağlantı bitene kadar bekletirdi; OAI gNB'si, kendisinde olmayan oturumun Release Command'ine yanıt vermez (`openair2/RRC/NR/rrc_gNB_NGAP.c`, `rrc_gNB_process_NGAP_PDUSESSION_RELEASE_COMMAND`, https://github.com/OPENAIRINTERFACE/openairinterface5g commit `c5d3ed26ded26cf8ac46e47dc6d9afc807c6dc93`). 12 s, gNB'nin bir RRC yordamına verdiği toplam 10 s'den uzun (`ran-protocols.md` 6.6), UE'nin PDU SESSION ESTABLISHMENT REQUEST'i yinelediği 16 s'den (T3580) kısadır [24.501 Tablo 10.3.1]. Sayaç 1 s adımlıdır, rapor 12–13 s arasında çıkar. Rapordan sonra gelen yanıt SMF'ye verilmez; geciken Setup Response'un kurduğu oturumu AMF, Release Command ile gNB'den kaldırır, çünkü gNB kurulu oturumun yeni kurulumunu reddeder [38.413 §8.2.1.4].
- **`n1n2_transfer`, UE CM-IDLE** [23.502 §4.2.3.3 adım 3b, §4.3.3.2 adım 3b]:

| `on_idle` | AMF | Yanıt |
|---|---|---|
| `page` | N1'i oturumun kuyruğunun sonuna ekler, N2'yi saklamaz, N2 istendiğini işaretler; paging sürmüyorsa başlatır | `paging`; UE'ye paging yapılamıyorsa `not_reachable`, hiçbir şey saklanmaz |
| `defer` | N1'i aynı kuyruğa ekler, paging yapmaz. N2 verilmez | `deferred` |

  UE CM-CONNECTED olunca AMF, yalnızca N2 istenmiş oturumlarda `update_sm_context(activate)` çağırır; saklı N1'leri sırayla gönderir: ilki, yanıtta `n2` varsa o oturumun kaynak kurma isteğindeki `PDU Session NAS-PDU`'da [38.413 §9.2.1.1, §9.2.2.1], diğerleri DL NAS TRANSPORT ile. Yalnız N1'i olan oturumun kullanıcı düzlemi açılmaz. Yanıt `released` ise oturumun N1'leri atılır. Paging başarısızsa `page` ile gelen N1'ler atılır, `n1n2_failed` bildirilir, `defer` olanlar kalır. Oturum bitince hepsi atılır. UE CM-CONNECTED iken `page` ile `defer` aynıdır: `sent`.
- **"UE ile eşitlenecek" işareti** (1.3, 7.4): UE CM-IDLE ise SMF komutu hemen `defer` ile verir ve T3591'i başlatmaz, çünkü komutun ne zaman gönderileceğini bilmez; işaret COMPLETE gelince kalkar. Bu durumda SMF `ACTIVE` kalır, yeni PCC değişikliğini bekletmez ve işaretliyken gelen COMPLETE'i kabul eder. Yanıtı kaybolan silme sonraki yanıtı kendine almasın diye SMF her yeni COMMAND'a bekleyen komutun işlemlerini de koyar; AMF `sent` döndürdüyse veya bekleyen komut artık bitmiş bir bağlantıda iletildiyse iki komut tek yanıtla biter. Kuralı ikinci kez silmek veya var olan kimlikle yeniden kurmak UE'de hata değildir [24.501 §6.3.2.4 a, durum 7, 11, 12, 14]. AMF'nin hâlâ sakladığı komut kendi yanıtını alır. `MODIFICATION_PENDING`'e geçseydi, COMPLETE gelmediğinde sonraki PCC değişiklikleri oturum boyunca bekler ve ses kurulamazdı. T3591 5. kez dolduysa SMF komutu oturumun sonraki değiştirmesinde veya sonraki `activate`'inde yeniden gönderir [23.502 §4.3.3.2 adım 1d].
- gNB'den gelen listeler (`FlowList`, `FailedList`) `try_push_back` ile doldurulur; sığmayan liste iletiyi geçersiz kılar. `push_back` süreci durdurur ve ağ girdisinde kullanılmaz (7.4).
- N2 SM bilgisi SMF'de C++ türüdür; ASN.1'e yalnızca AMF'nin NGAP katmanı çevirir. SMF, ASN.1'e bağlı değildir.
- Akış kaybı `UpReportSink` ile gelmez: UPF tek bir QoS akışının kaybını göremez, yalnızca DL verisi, kullanım ve tünel hatası bildirir [29.244 §7.5.8.1]. gNB kaybı N2'den bildirir; SMF bunu `update_sm_context` ile alıp `rule_report` ile PCF'ye verir.
- SMF her oturumu `session_established` ile PCF'ye bildirir; kural yalnızca AF isteği gelince `apply_rules` ile döner.

**Hata kodları:**

| Çağrı | `Errc` | Anlamı ve sonucu |
|---|---|---|
| `deconceal`, `get_auth_vector`, `authenticate` | `not_found` | Abone yok; SUCI'nin `key_id` ve profiline uyan anahtar yok → #9 (2.5) |
| | `permission_denied`, `parse_error` | SUCI'nin MAC'i yanlış; SUCI bozuk → #9 |
| | `no_resource`, `io_error` ve diğerleri | Bağlam sınırı dolu veya SQN sayacı sonunda; SQN yazılamadı; iç hata → UE doğrulanmışsa #22, değilse ret gönderilmeden bırakma (2.5) |
| `confirm` | `permission_denied` | RES* yanlış (2.4) |
| | `invalid_state` ve diğerleri | Bağlam yok; iç hata → yukarıdaki gibi |
| `sm_data` | `not_found`, `unsupported` | #27, #70 (2.6) |
| `ImsSubscriberData` | `not_found`, `invalid_argument` | 5001; 5002 (IMPI ≠ IMPU) |
| | `invalid_state` | 5005: başka S-CSCF atanmış; yanıttaki ad `locate`'ten alınır |
| | `io_error` ve diğerleri | 5012. SAR tür 0'da ad uymazsa `permission_denied` döner, yani 5012 [29.228 §6.1.2.1, §8.1.2] |
| `PolicyAuthorization` | `not_found`, `permission_denied`, `parse_error` | 5065, 5063, 5061 |

`locate`'te `registered` = `false` hata değildir, `dia` 5003 gönderir.

**`dia`: Rx ve Cx bağdaştırıcısı.** Diameter mesajını iç çağrıya çevirir, iş kuralı içermez. Kodlama, bütün Cx ve Rx mesajlarının zorunlu ortak AVP'leri, komutların AVP'leri ve hata kodları `ims.md` 6.5'tedir.

| İç arayüz | Diameter |
|---|---|
| `PolicyAuthorization` | AAR: yeni Session-Id'de `create`, bilinende `update`; STR: `remove` [29.214 §5.6]. AAA, gNB beklenmeden gönderilir |
| `AfEventSink` | `allocation_failed`, `resources_lost`, `session_terminated` → ASR [29.214 §4.4.6.1, §4.4.6.2]. `resources_allocated` ve `modification_failed` için mesaj yok. RAR hiç gönderilmez. P-CSCF'nin bağı kapalıysa `dia` Session-Id'yi saklar ve ASR'yi yeni CER/CEA'dan hemen sonra gönderir (`ims.md` 2.6) |
| `ImsSubscriberData` | UAR `authorize`, MAR `auth_vector`, SAR `assign_scscf`, LIR `locate` [29.229 §6.1]. MAA, isteğin User-Name ve Public-Identity'sini geri taşır; RAND‖AUTN, XRES, CK ve IK ikilidir. LIR, IMPU'yu `sip:` veya `tel:` biçimiyle sorar; ikisi de ayrı satırdır (4.4). S-CSCF adı MAR'da atanır; SAR'da tür 4, 5 ve 8, RTR (`withdraw`) ve `link_lost` kaydı ve adı siler; tür 9 ve 10, kayıt yoksa adı siler [29.228 §6.1.2.1]. UAR'da ad boşsa atanmış S-CSCF yoktur (`ims.md` 6.5). SAA'nın User-Data'sı `ImsProfile::identities` sırasını korur: S-CSCF, kümedeki yasaklı olmayan ilk kimliği varsayılan IMPU sayar [29.228 §6.5.1.1]. `barred` kimlik `BarringIndication` = 1 taşır ve yalnızca kayıtta kullanılabilir [29.228 Ek B.2.1] |
| `ImsDeregistration` | `withdraw` profil döndürürse tek RTR: User-Name ve bütün Public-Identity'ler [29.229 §6.1.9]. Tek çağıran SMF'dir: 5G kaydı UE, ağ veya zaman aşımıyla silinince AMF her oturumu SMF'de bırakır [23.502 §4.2.2.3.2 adım 2, §4.2.2.3.3 adım 4]; `ims` oturumu olmayan UE'nin IMS kaydı da yoktur |
| `ImsStateSink` | `up`: üç eşin CER/CEA'sı tamam. `link_lost`: birinin bağı koptu. `down`: `link_lost`'tan `ims.down_hold_s` sonra |

`ImsStateSink`'i uygulayanlar: PCF (`link_lost`: bütün AF oturumlarını ve kurallarını siler, sildiği **her** AF oturumu için `session_terminated` bildirir; sonradan gelen `remove` yok sayılır), HSS işlevi (`link_lost`: IMS kayıtlarını siler), SMF (`up`: P-CSCF kurtarması), AMF (`up`, `down`: VoPS).

Bağımlılık yönü: `amf → {ausf, smf, udm, nas, security}`, `smf → {udm, pcf, upf, nas}`, `ausf → {udm, security}`, `udm → {security}`, `dia → {pcf, udm}`. `nas`, `security`, `pcf` ve `upf` diğer çekirdek modüllerine bağlı değildir. Ters yöndeki çağrılar (`AmfN1N2`, `SmPolicySink`, `ImsDeregistration`, `ImsStateSink`) yalnızca `api.h` başlığını görür; nesneleri `app` bağlar. Testte sahte (fake) gerçekleme takılır. Bir modülün `api.h`'si yalnızca `core/types.h`'yi ve başka `api.h`'leri içerir. Yön, `src/core/CMakeLists.txt`'teki `GSTACK_CORE_DEPS_*` ve `GSTACK_CORE_CALLBACKS_*` listelerindedir: bağlamayı CMake, `#include`'u `check_arch.py` aynı listelerle denetler.

### 8.3 Geliştirme sırası

| Dalga | İş paketi | Önkoşul | Bitti ölçütü |
|---|---|---|---|
| 0 | Arayüz başlıkları (8.2, IMS arayüzleri dahil), ortak tipler, SQL şeması (5) | `platform.md` iskeleti | Derlenir, sahte gerçeklemeler var |
| 1 (paralel) | `security` | Dalga 0 | Bölüm 9.1 vektörlerinin tamamı |
| 1 (paralel) | `nas` | Dalga 0 | Gidiş-dönüş, bozuk girdi testleri |
| 1 (paralel) | `upf` | Dalga 0 | 6.3 ölçümü yinelenir, sızıntı/kayıp yok |
| 1 (paralel) | `udm` deposu ve `gstack-subscriber` | Dalga 0 | `kill -9` sonrası SQN geri gitmez |
| 1 (paralel) | `pcf` | Dalga 0 | [29.513] Tablo 7.2.3-1, 7.2.3-2 ve 7.3.3-1 kurallarının tablo testi; girdi ve beklenen sonuç `ims.md` 3.3'teki örnek ve türevleri; oturum bağlama |
| 1 (paralel) | `udm` HSS işlevi | Dalga 0 | IMS vektörü [35.208] setleriyle; `usim`/`isim` sayaçları, AUTS |
| 1 (paralel) | Kamailio yapılandırması, derleme betiği, yama, `gen_site.py`, systemd birimleri | Dalga 0, `libmnl-dev` | Sahte Rx/Cx ucuyla `ims.md` 6.7'deki deneylerin tümü |
| 2 (paralel) | `ausf` + `udm` ARPF/SIDF | security, udm deposu | Uçtan uca AKA birim testi |
| 2 (paralel) | `smf` | nas, upf arayüzü | Sahte AMF ile kurma/bırakma/tampon |
| 2 (paralel) | `amf` 5GMM durum makinesi | nas, security arayüzü | Sahte AUSF/SMF ile tüm yordamlar |
| 2 (paralel) | `dia` | `pcf`, `udm` HSS işlevi, Kamailio paketi | Gidiş-dönüş ve bozuk girdi (fuzz) testleri; Kamailio ile bütün komutlar; `ims.md` 2.6'daki takılma deneyi |
| 2b (paralel) | `smf` GBR akış ve ağdan değiştirme | `smf`, `pcf` | Sahte gNB ve UE ile kur/değiştir/sil, ret ve Notify |
| 2b (paralel) | `amf` ses yeteneği denetimi ve VoPS | `amf` durum makinesi | Sahte gNB ile ilk, mobility ve periodic kayıt; yanıtsız denetim |
| 2b (paralel) | `upf` DNN başına TUN, UE'ler arası anahtarlama | `upf` | İki sahte UE arasında RTP, gecikme ölçümü |
| 3 | NGAP bağlama, `app` | Ortak NGAP codec'i, SCTP | UERANSIM kaydı ve ping |
| 3 | Çekirdek + Kamailio | Dalga 1 ve 2 | `ims.md` 10.1 |
| 4 | Birlikte çalışma ve telefon | Dalga 3, gNB; ses için RAN'da 5QI 1 | Bölüm 9.3, 9.4; `ims.md` 10.2 |

---

## 9. Doğrulama

### 9.1 Resmi test verileri

| Birim | Kaynak |
|---|---|
| MILENAGE | [35.207] (6 set, ara değerlerle), [35.208 §4.3.1–4.3.20] (20 set) |
| Keccak-f[1600], TUAK | [35.232 §5–§7], [35.233 §5, §6] |
| SUCI Profil A / B | [33.501 §C.4.3.1] / [33.501 §C.4.4.1] |
| 128-NEA1 | [35.217] (UEA2 verisi) [33.501 §D.4.2] |
| 128-NIA1 | [33.401 §C.4], 7 set [33.501 §D.4.3] |
| 128-NEA2 | [33.401 §C.1], 6 set [33.501 §D.4.4] |
| 128-NIA2 | [33.401 §C.2], 8 set [33.501 §D.4.5] |
| K_AUSF…K_gNB zinciri | 33.501'de sayısal vektör yoktur; UERANSIM ile karşılıklı doğrulama (9.3) |

### 9.2 Kendi testlerimiz

- **NAS codec:** her mesaj için kodla→çöz→karşılaştır; IE uzunluk sınırları; kesik, uzatılmış ve bit çevrilmiş girdilerle ASan/UBSan altında çökme olmaması; UERANSIM'den kaydedilen gerçek mesajlar regresyon verisi olur. Bağımsız çözücü olarak Wireshark/`tshark` kullanılabilir (aday sürüm `3.6.2-2`, kurulu değil).
- **Durum makinesi:** sahte saat ile her zamanlayıcı yolu (tekrar, 5. zaman aşımı); tanımsız geçiş taraması.
- **SQN:** vektör ile veritabanı yazması arasında süreç öldürme; deponun her yazma ve sync noktasında öldürme; yalnızca sync edilen veriyi bırakan elektrik kesintisi modeli (`tests/core/udm_store/durability_test.cpp`); AUTS: SQN_HE aralıktayken değişmez, aralık dışında ve MAC-S doğruysa yazılır, MAC-S yanlışsa değişmez.
- **Veritabanı kilidi:** dosyalardaki her yazma, sync ve silme kilit altındadır (SQLite'ın dosya katmanında sayılır); kilidi tutan süreç durdurulunca yazma 1 s sonra hata döner, öldürülünce hemen sürer; iki süreç aynı anda yazar ve checkpoint yapar (`tests/core/udm_store/write_lock_test.cpp`).
- **UPF:** `unshare -Urn` ile ayrıcalıksız ağ ad alanında TUN testi; AMBR doğruluğu; tamponlama sırası; 6.3 kıyaslaması.
- **Yeniden başlatma:** bölüm 7.4'teki her satır bir test.
- **Ses akışı:** sahte gNB ve UE ile Modify (kabul, ret, kısmi), Notify, Capability Check, süren aramada değişiklik reddi (gNB, UE, T3591), değiştirme sırasında SERVICE REQUEST, korunan ve korunmayan nedenlerle UE Context Release, oturumun Notify ile bırakılması; UPF'de UL PDR'nin istekten önce, DL PDR'nin yanıttan sonra değiştiği denetlenir.
- **Boştaki UE:** `gstun1`'e yazılan paket → PAGING → servis isteği → sıranın korunması; yanıtsız paging'de tamponun boşalması.
- **Anahtarlama:** iki sahte UE arasında RTP; paket `gstun1`'de görünmez, `internet` ile `ims` arasında geçmez; `ims`'te ses kuralı yokken UE'den UE'ye ve P-CSCF dışından gelen paket atılır.

### 9.3 Bağımsız gNB/UE simülatörleri

| Yordam | UERANSIM 3.4.0 | PacketRusher 2.0.0 |
|---|---|---|
| Kayıt, kayıt silme | Var; mobility/periodic dahil, deregistration iki yönde | Var |
| 5G-AKA, SMC, Identity | Var | Var |
| NAS algoritmaları | NIA1–3, NEA1–3 | Varsayılan yapılandırma: NIA2, NEA0/NEA2 |
| SUCI null / A / B | Var | Var |
| PDU oturumu kurma/bırakma | Var (IPv4, SSC 1) | Var; UE başına en çok 15 oturum, IPv4/IPv6/IPv4v6 |
| PDU oturumu değiştirme | Yok | Belirtilmemiş |
| Service request, paging | Var | CM-IDLE / Service Request var |
| Handover | – | Xn, N2 |
| Kullanıcı düzlemi | TUN | `ebpf` (kernel ≥ 6.6), `gtp5g`, `userspace` |

Kaynak: [UERANSIM], [PACKETRUSHER]. UERANSIM wiki'sindeki özellik tablosu şifreli SUCI'yi desteklenmiyor gösterir; güncel kaynak kodu, örnek yapılandırma ve 3.4.0 sürüm notu Profil A ve B'yi destekler. PDU oturumu değiştirme yordamı iki araçla da doğrulanamaz; kendi sahte gNB ve UE testimiz ve gerçek telefonla sınanır. UERANSIM 3.4.0 gNB'si PDU Session Resource Modify Request ve UE Radio Capability Check Request'i işlemez (`src/gnb/ngap/transport.cpp`): IMS'li aboneyle kayıtta denetim zaman aşımına uğrar ve VoPS 0 olur, `ims` oturumu ve 5QI 5 akışı yine de sınanabilir.

**Karar:** Simülatörler ayrı ağ ad alanında (`veth` ile) çalıştırılır; aynı ad alanında UE TUN'u ile çekirdek TUN'u aynı UE adresleri için çakışır.

Kabul ölçütleri:

1. UERANSIM: kayıt → `internet` ve `ims` oturumları → `ping` → iperf3 → idle → paging → servis isteği → bırakma → kayıt silme; NIA1/NEA1 ve NIA2/NEA2 ile, SUCI null, A ve B ile.
2. PacketRusher: aynı dizi, 1000 kayıt/kayıt silme döngüsü; bellek ve UE bağlamı sızıntısı yok.
3. 24 saat sürekli trafik; süreç yeniden başlamaz, sayaçlarda beklenmeyen kayıp yok.
4. Çekirdek `kill -9` ile öldürülüp yeniden başlatılır; UE kendi başına yeniden bağlanır.

### 9.4 Gerçek telefon

Önkoşul: gStack gNB'si veya N2/N3 konuşan başka bir gNB. PLMN, telefon türüne göre 4.1'den seçilir. Telefon ayarları: 5G SA açık, APN = DNN, IPv4, SIM ve hücre PLMN'i farklıysa data roaming açık [SRSRAN-COTS]; VoLTE/VoNR aşağıdaki aşamaya göre. Kimlik doğrulama reddinden veya 5. başarısız denemeden sonra telefon kapatılıp açılır (2.5).

| Aşama | Abone ve telefon | Sıra |
|---|---|---|
| 1. Veri | IMS'i kapalı abone; VoLTE/VoNR kapalı | SUCI Profil A ile kayıt → veri → 10 dk bekleme (IMS'siz kopma denetimi) → ekran kapalı idle ve paging → uçak modu aç/kapa 50 kez → çekirdek yeniden başlatma |
| 2. Ses | IMS'li abone, ses için geçerli PLMN (4.1), SIM ve hücre PLMN'i aynı; VoLTE/VoNR açık | `ims.md` 10.2 ölçütleri; bir CSCF sürecini ve çekirdeği arama dışında yeniden başlatma: telefon yeniden IMS kaydı yapar |

---

## 10. Açık noktalar

### Kullanıcı kararı gerekenler

| # | Konu | Belgedeki varsayım |
|---|---|---|
| K2 | PLMN değeri | Yok; yapılandırmada zorunlu alan. Telefon modeli belli olunca (kullanıcı sonraya bıraktı) 4.1 tablosundan belirlenir; ses isteniyorsa ses sütunu geçerlidir |
| K3 | Telefonun marka, model ve işletim sistemi sürümü nedir? | Yok; PLMN, IMS'siz kalma süresi ve telefon ayarları buna bağlı |
| K4 | IPv6 ilk sürümde istenecek mi? | Hayır; IPv4. IMS, IPv6 gerektirmez [NG.114 §4.9] |
| K5 | SIM MILENAGE mi TUAK mı; ADM anahtarı elde mi (SUCI dosyalarını yazmak için gerekir)? | MILENAGE, ADM var |

Kapanan kararlar: K1 — tüm NF'ler gStack'indir, SBI ve PFCP yazılmaz (0.1). K6 — IMS kapsamdadır, tasarımı `ims.md`'dedir. I1 — IMS sunucusu Kamailio'dur (`ims.md` 6); PCF, HSS işlevi ve Diameter ucu (`dia`) gStack'indir (8.2). K7 — `libsqlite3-dev` kullanımı onaylandı, paket kurulu.

### Doğrulanamadı

- Doğrulanamadı: PacketRusher'ın varsayılan yapılandırma dışında hangi NAS algoritmalarını desteklediği.
- Doğrulanamadı: Android telefonların 999 ve 001 dışındaki PLMN'lere üretici kısıtı uygulayıp uygulamadığı; telefon modeli belli olunca denenecek.
- Doğrulanamadı: Uçak modunun, telefonu kapatmak gibi yasaklı TAI listesini ve T3247'yi temizlediği; standart yalnızca kapatmayı ve SIM'i çıkarmayı sayar [24.501 §5.3.13].
- Doğrulanamadı: 6.7'deki geçiş kurallarının Docker ve ufw etkinken çalışması; bu makinede ikisi de etkin değil, kurallar belgelerinden alındı.
- Doğrulanamadı: PacketRusher'ın PDU oturumu değiştirme desteği.
- Doğrulanamadı: Kullanıcının telefonunun IMS'siz SA ağında kalma süresi ve PCO MTU değerine uyması; telefonla ölçülecek.
- Doğrulanamadı: T3513, `voice_check_s` (2 s), `ims.down_hold_s` (30 s), tampon sınırı (512 paket / 5 s; `ims` 64 paket), `ims` AMBR ve ARP değerleri, back-off (30/60 s) ve `restart_quiet_ms` (10 s) için standart değer yok; tasarım seçimidir, ölçümle ayarlanır.
- Doğrulanamadı: Telefonların P-CSCF kurtarmasını (0x0012 ile MODIFICATION COMMAND, #39 ile RELEASE COMMAND) uyguladığı ve P-CSCF adresi değişmeden yeniden kaydolduğu; standart kuralı 7.4'tedir, telefonla ölçülecek.
- Doğrulanamadı: UPF içi anahtarlamanın gecikmesi ve CPU payı; 6.3 ölçümü yalnızca TUN yolunu kapsar ve dizüstünde yapıldı; Orin NX'te TUN yolu da ölçülmedi.
- Doğrulanamadı: 001/01'de iPhone'un IMS'i açtığı ve Android'in 999/99'da IMS'i kapattığı; dayanak tek projenin belgesidir [DO5G-T], 999/99 oradaki 999/70 örneğinden çıkarımdır.
- Doğrulanamadı: DPDK `r8169` sürücüsünün Ubuntu 22.04'teki `dpdk-dev 21.11.9` sürümünde bulunduğu; karar buna bağlı değildir.
- Doğrulanamadı: ITU'nun MCC 001'i test ağlarına ayırdığına dair resmi metin; 001/01 için dayanak [34.108 §8.3.2.54]'tür.

---

## 11. Kaynaklar

### 3GPP (ETSI yayını)

`https://www.etsi.org/deliver/etsi_ts/` altındaki yollar:

| Kısaltma | Belge ve sürüm | Yol |
|---|---|---|
| 23.003 | TS 23.003 V17.11.0 | `123000_123099/123003/17.11.00_60/ts_123003v171100p.pdf` |
| 23.228 | TS 23.228 V17.3.0 | `123200_123299/123228/17.03.00_60/ts_123228v170300p.pdf` |
| 23.380 | TS 23.380 V17.3.0 | `123300_123399/123380/17.03.00_60/ts_123380v170300p.pdf` |
| 23.501 | TS 23.501 V17.15.0 | `123500_123599/123501/17.15.00_60/ts_123501v171500p.pdf` |
| 23.502 | TS 23.502 V17.15.0 | `123500_123599/123502/17.15.00_60/ts_123502v171500p.pdf` |
| 23.503 | TS 23.503 V17.11.0 | `123500_123599/123503/17.11.00_60/ts_123503v171100p.pdf` |
| 23.527 | TS 23.527 V17.6.0 | `123500_123599/123527/17.06.00_60/ts_123527v170600p.pdf` |
| 24.007 | TS 24.007 V17.5.0 | `124000_124099/124007/17.05.00_60/ts_124007v170500p.pdf` |
| 24.008 | TS 24.008 V17.9.0 | `124000_124099/124008/17.09.00_60/ts_124008v170900p.pdf` |
| 24.229 | TS 24.229 V17.19.0 | `124200_124299/124229/17.19.00_60/ts_124229v171900p.pdf` |
| 24.501 | TS 24.501 V17.18.1 | `124500_124599/124501/17.18.01_60/ts_124501v171801p.pdf` |
| 29.214 | TS 29.214 V17.6.0 | `129200_129299/129214/17.06.00_60/ts_129214v170600p.pdf` |
| 29.228 | TS 29.228 V17.1.0 | `129200_129299/129228/17.01.00_60/ts_129228v170100p.pdf` |
| 29.229 | TS 29.229 V17.3.0 | `129200_129299/129229/17.03.00_60/ts_129229v170300p.pdf` |
| 29.244 | TS 29.244 V17.10.0 | `129200_129299/129244/17.10.00_60/ts_129244v171000p.pdf` |
| 29.281 | TS 29.281 V17.5.0 | `129200_129299/129281/17.05.00_60/ts_129281v170500p.pdf` |
| 29.509 | TS 29.509 V17.12.0 | `129500_129599/129509/17.12.00_60/ts_129509v171200p.pdf` |
| 29.512 | TS 29.512 V17.18.0 | `129500_129599/129512/17.18.00_60/ts_129512v171800p.pdf` |
| 29.513 | TS 29.513 V17.14.0 | `129500_129599/129513/17.14.00_60/ts_129513v171400p.pdf` |
| 29.514 | TS 29.514 V17.16.0 | `129500_129599/129514/17.16.00_60/ts_129514v171600p.pdf` |
| 31.102 | TS 31.102 V17.18.0 | `131100_131199/131102/17.18.00_60/ts_131102v171800p.pdf` |
| 31.103 | TS 31.103 V17.0.0 | `131100_131199/131103/17.00.00_60/ts_131103v170000p.pdf` |
| 33.102 | TS 33.102 V17.0.0 | `133100_133199/133102/17.00.00_60/ts_133102v170000p.pdf` |
| 33.203 | TS 33.203 V17.1.0 | `133200_133299/133203/17.01.00_60/ts_133203v170100p.pdf` |
| 33.220 | TS 33.220 V17.4.0 | `133200_133299/133220/17.04.00_60/ts_133220v170400p.pdf` |
| 33.401 | TS 33.401 V17.7.0 | `133400_133499/133401/17.07.00_60/ts_133401v170700p.pdf` |
| 33.501 | TS 33.501 V17.16.0 | `133500_133599/133501/17.16.00_60/ts_133501v171600p.pdf` |
| 34.108 | TS 34.108 V15.2.0 | `134100_134199/134108/15.02.00_60/ts_134108v150200p.pdf` |
| 35.205–35.208 | TS 35.205/206/207/208 V17.0.0 | `135200_135299/1352xx/17.00.00_60/ts_1352xxv170000p.pdf` |
| 35.217 | TS 35.217 V17.0.0 | `135200_135299/135217/17.00.00_60/ts_135217v170000p.pdf` |
| 35.231–35.233 | TS 35.231/232/233 V17.0.0 | `135200_135299/1352xx/17.00.00_60/ts_1352xxv170000p.pdf` |
| 38.101-1 | TS 38.101-1 V17.23.0 | `138100_138199/13810101/17.23.00_60/ts_13810101v172300p.pdf` |
| 38.306 | TS 38.306 V17.17.0 | `138300_138399/138306/17.17.00_60/ts_138306v171700p.pdf` |
| 38.412 | TS 38.412 V17.1.0 | `138400_138499/138412/17.01.00_60/ts_138412v170100p.pdf` |
| 38.413 | TS 38.413 V17.15.0 | `138400_138499/138413/17.15.00_60/ts_138413v171500p.pdf` |
| 38.415 | TS 38.415 V17.1.0 | `138400_138499/138415/17.01.00_60/ts_138415v170100p.pdf` |

### Diğer

| Kısaltma | Adres |
|---|---|
| SNOW3G | ETSI/SAGE, UEA2 & UIA2 Document 2, v1.1: https://www.gsma.com/aboutus/wp-content/uploads/2014/12/snow3gspec.pdf |
| NG.114 | GSMA NG.114 V11.0: https://www.gsma.com/newsroom/wp-content/uploads/NG.114-v11.0.pdf |
| RFC1624 | Computation of the Internet Checksum via Incremental Update: https://www.rfc-editor.org/rfc/rfc1624.txt |
| RFC1812 | Requirements for IP Version 4 Routers: https://www.rfc-editor.org/rfc/rfc1812.txt |
| RFC6733 | Diameter Base Protocol: https://www.rfc-editor.org/rfc/rfc6733.txt |
| DO5G-T | https://github.com/herlesupreeth/docker_open5gs/blob/master/TROUBLESHOOTING.md |
| E.212 | ITU-T E.212 (06/2024): https://www.itu.int/rec/T-REC-E.212 |
| APPLE | https://support.apple.com/guide/deployment/depac6747317/web |
| SRSRAN-COTS | https://docs.srsran.com/projects/project/en/latest/tutorials/source/cotsUE/source/index.html |
| OPEN5GS | https://open5gs.org/open5gs/docs/guide/01-quickstart/ |
| PYSIM | https://downloads.osmocom.org/docs/pysim/master/html/suci-tutorial.html |
| SQLITE-WAL | https://sqlite.org/wal.html |
| SQLITE-NULL | https://sqlite.org/lang_createtable.html#unique_constraints |
| SQLITE-ALTER | https://sqlite.org/lang_altertable.html#otheralter |
| SQLITE-PRAGMA | https://sqlite.org/pragma.html#pragma_foreign_keys |
| NFT | nft(8), nftables 1.0.2, "Verdict statement" (yerel kılavuz sayfası): https://www.netfilter.org/projects/nftables/manpage.html |
| DOCKER | https://docs.docker.com/engine/network/packet-filtering-firewalls/ ve https://docs.docker.com/engine/network/firewall-iptables/ |
| UFW | ufw(8), 0.36.1 (yerel kılavuz sayfası) |
| SYSTEMD | systemd.service(5), systemd.unit(5), systemd.exec(5) (yerel kılavuz sayfaları) |
| AFXDP | https://docs.kernel.org/networking/af_xdp.html |
| TUNTAP | https://docs.kernel.org/networking/tuntap.html |
| DPDK | https://doc.dpdk.org/guides-21.11/linux_gsg/sys_reqs.html |
| UERANSIM | https://github.com/aligungr/UERANSIM (sürümler: `/releases`, özellikler: `/wiki/Feature-Set`; gNB NGAP dağıtıcısı: `/blob/v3.4.0/src/gnb/ngap/transport.cpp`) |
| PACKETRUSHER | https://github.com/HewlettPackard/PacketRusher |
