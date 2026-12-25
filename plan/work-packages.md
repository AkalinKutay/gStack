# gStack İş Paketleri

Geliştiricilere doğrudan verilecek 115 paket. Aşamalar ve bitiş ölçütleri [roadmap.md](roadmap.md)'de, bütün resim [architecture.md](../docs/architecture.md)'dedir. H1–H11, kullanıcıyla yapılacak adımlardır (`roadmap.md` 4).

---

## 1. Kullanım

Her paketin tek geliştiricisi ve ondan farklı bir denetçisi vardır. Geliştirici önce `platform.md` 8'i, sonra paketin "Belge" satırını okur.

1. Yalnızca "Yazar" satırındaki yollara yazılır. İç içe yollarda dar olan geçerlidir: başka pakete adıyla ayrılmış dosyayı dizinin sahibi yazmaz.
2. Başka paketin dosyasındaki hata düzeltilmez, raporlanır; sahibi düzeltir. A1, A2 ve A3 başlıkları değişecekse bağlı paketler durur ve birlikte güncellenir.
3. Belgede eksik veya hata bulunursa önce belge güncellenir, sonra kod yazılır (`platform.md` 8.3, madde 1).
4. Dış 5G projelerinden kod alınmaz; yalnızca karşı uç olarak çalıştırılırlar.
5. Geliştirici paket kurmaz, root istemez, commit ve push yapmaz. Denetimden geçen iş commit edilir ve otomatik gönderilir (`platform.md` 7.4, 8.4).
6. Süre ölçen paketler aynı anda ölçmez; makine tektir.
7. x86 paketleri çekirdekleri skaler ve AVX2 yollarıyla verir; NEON eşleri J8'dedir (`platform.md` 8.3, madde 10).

**Ortak bitiş ölçütü.** Her paketin "Bitiş" satırındaki altı madde şöyle denetlenir:

| Madde | Denetim |
|---|---|
| Derleyici uyarısı yok | `dev` ve `release` preset'i, `-Werror` |
| Birim testler geçer | `ctest -L unit`; önceki paketlerin testleri de geçer |
| Sanitizer temiz | `asan` preset'i (ASan + UBSan); thread kullanan pakette `tsan` da |
| clang-format uygun | `format.sh`, `tidy.sh`, `check_arch.py` |
| RT yasakları | `platform.md` 8.2; testler `rt_guard` altında koşar. `rt_guard` C4'tedir: ondan önce biten C1, C2 ve C6'nın bu maddesi C4 bitince kapanır |
| Bağımsız denetim | Denetçi, `platform.md` 8.3 listesi ve standart metniyle bakar; bulgular kapanır, denetçi yeniden bakar |

Yalnız Python yazan paketlerde ilk beş madde, vektörleri okuyan C++ testinde aranır.

---

## 2. UE benzetimi: iki UE, iki rol

İkisi de gerekir; biri diğerinin yerine geçmez.

| | gStack test UE'si (`src/sim`) | OAI nrUE |
|---|---|---|
| Rol | Gerileme: her değişiklikte, CI'da, sanitizer altında | **Kabul kanıtı:** L1, L2, L3 ve NAS'ın bizim yazmadığımız bir UE ile çalışması |
| Neden gerekli | `sim` testleri adımlı ve belirlenimcidir (`platform.md` 3.3, 7.1); 32 UE, hata ekleme, PGO yükü; ROHC ve GBR akışını nrUE listelemez (`ran-protocols.md` 15), PRACH B4'ü desteklemez (`phy.md` 3.2) | Kendi vericimizin kendi alıcımızla çalışması uygunluk kanıtı değildir (`phy.md` 8.2, `ran-protocols.md` 13.3) |
| Bağlantı | `ChannelHub` ucu | `ChannelHub`'ın ZMQ köprüsü (F5), UE başına bir çift |
| Örnekleme | 23,04 / 46,08 MS/s | Aynı: `-E` seçeneği 51 PRB'de 23,04, 106 PRB'de 46,08 MS/s verir ([OAI-NR]) |
| Ses | ROHC'li 5QI 1 akışı | Yetenek dosyası (`--uecap_file`) ROHC bildirmez; akış ROHC'siz kurulur (`ran-protocols.md` 4.6), VoPS biti 0 kalır (6.8.4), aramayı `ims_client` yine kurar |
| SIP | İkisinde de K22'nin `ims_client`'ı, UE'nin TUN arayüzünde koşar | Aynı |
| Paketler | S1–S5, S7–S9 | T5, I3, I4, V4, E2 |

Üçüncü uç, **sahte gNB**'dir (S6): radyo katmanı yoktur; çekirdeği ve IMS'i S1'in NAS'ı ile sürer. UERANSIM gNB'sinin işlemediği Session Modify ve Capability Check, çekirdek testlerinde onunla sınanır (`core-network.md` 9.3). Kabul kanıtı değildir.

**Kendi kendini doğrulamaya karşı kurallar:**
1. Hiçbir aşama yalnızca test UE'si ile kapanmaz; ölçütler nrUE, UERANSIM, PacketRusher, Open5GS, free5GC, Kamailio ve Wireshark'a bağlıdır.
2. Test UE'sini, gNB'nin karşılık gelen kodunu yazmamış ve okumamış geliştirici yazar. Ortak kullanılan yalnızca şunlardır: dış vektörle sınanan L1 çekirdekleri, kripto, ASN.1 ve NAS codec'i; ayrıca RLC ve PDCP.
3. S3'ün ürettiği sinyal, T3 ve Sionna ile eşleşmeden P16'da kullanılmaz.
4. RLC ve PDCP iki uçta ortak olduğundan onların kabulü yalnızca nrUE iledir.

Kaynaklar: [OAI-NR] https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/common/utils/nr/nr_common.c (`get_samplerate_and_bw`) ve `executables/softmodem-common.h` (`-E`); [OAI-ZMQ] aynı depo, `radio/zmq/zmq_radio.cpp`; [OAI-UE] aynı depo, `doc/runmodem-nrue.md`.

---

## 3. Dalgalar

| Dalga | Aynı anda yürüyebilen paketler | Sayı |
|---|---|---|
| 1a | B1 | 1 |
| 1b | C1, C2, C6, C7, T5 | 5 |
| 1c | C4, C8 | 2 |
| 1d | C3, C5 | 2 |
| 2a | A1, A2, F1, T1, T4, R14, K22, K23 | 8 |
| 2b | A3 | 1 |
| 3 | P1, P2, P3, P4, T2, T3, F2, F5, F3, F4, R1, R2, R3, R4, R5, R6, R7, K1, K2, K3, K4, K5, K16, J1 | 24 |
| 4 | P5, P6, P7, P8, P9, R8, R9, R10, R16, K6, K8, K9, K12, V1, S1 | 15 |
| 5 | P10, P11, P12, P13, R11, R12, K7, K10, K19, K11, K13, S2, S3, S4, S6, V3, P18, J2, J8 | 19 |
| 6 | S8, S9, P14, P16, R13, V2, K14, K15, J3, J5, J7 | 11 |
| 7 | S7, P15, R17, K20, K18, R15, J4 | 7 |
| 8 | V5, K21, G1, I1, K17, P17, J6, J11 | 8 |
| 9 | G2 | 1 |
| 10 | S5, I3, J9 | 3 |
| 11 | I2, I4, V4, E1, E2, J10 | 6 |
| 12 | Z1, Z2 | 2 |

- Dalga, bağımlılıkların sırasıdır. Bağımlılıkları kapanmış paket, dalgasını beklemeden başlatılabilir.
- Dalga 1 dört adımdır: a tek başına, sonra b, c, d.
- En uzun bağımlılık zinciri: B1 → C1 → A1 → A3 → R1 → R8 → R11 → R13 → R17 → G1 → G2 → S5 → I2 → Z1.
- Dış girdi bekleyen paketler:

| Girdi | Bekleyen |
|---|---|
| T5 (root istemez) | T1, T2, T3, S3, P13, P16, I1, I2, I3; Sionna veya `nr_pucchsim` karşılaştırması olmadan bu paketler kapanmaz |
| H1 | K16 (ardından K15, K18, K17, V4), V5, K23'ün SIPp kısmı, J7 (ardından J11); I3'ün kayıt çözümü (ardından I4, J10, E2) |
| H2 (yalnız `gtp5g` modülü) | I2'nin free5GC kısmı |
| H11 | K17'nin 5. ve 6. ölçütü |

- H1'in `libmnl-dev`, `libpcap-dev`, `tshark` ve `sip-tester` paketleri için geliştirme sırasında root gerekmez: Ubuntu'nun imzalı paketleri sisteme kurulmadan, kullanıcı dizinine açılarak kullanılır. Gerçek kurulum (root) H1'dedir; paketlerin H1 kayıtları bu dördünde onu anlatır.
- J paketlerini yalnızca diğer J paketleri ve Z2 bekler; x86 yolu ve Z1 onlara bağlı değildir.

---

## 4. Paketler

### Dalga 1: iskelet ve `src/common`

#### B1 · Derleme iskeleti ve temel türler

| | |
|---|---|
| Amaç | Boş depodan, bütün preset'leri çalışan bir CMake projesi kurmak. Sonraki paketler kök dosyalara dokunmadan kendi dizinini ekler. |
| Yazar | `CMakeLists.txt`, `CMakePresets.json`, `.clang-format`, `.clang-tidy`, `.gitignore`, `.github/workflows/ci.yml`, `cmake/`, `src/CMakeLists.txt`, `tests/CMakeLists.txt`, `scripts/dev/format.sh`, `scripts/dev/tidy.sh`, `scripts/dev/check_arch.py`, `scripts/test/bench_compare.py`, `src/common/types.h`, `src/common/result.h`, `src/common/arch/`, `src/common/simd/`, `tests/common/base/` |
| Bağımlı | — |
| Belge | `platform.md` 4, 4.8, 5, 5.1, 6, 7.4, 8, 9; `orin-nx.md` 7.1, 7.2 |
| Arayüz | `gstack_options`, `gstack_add_module()`, `gstack_add_kernels()`, `gstack_add_test()`, `gstack_add_fuzz()`, `gstack_add_bench()`; `cs16`, `cf32`, `AlignedVector`, `StaticVector`, `Result<T>`, `arch::*`, `simd::cpu()`, `simd/avx2.h`, `simd/neon.h`. Modül kaynakları `GLOB CONFIGURE_DEPENDS` ile toplanır; kök dosya, `CMakeLists.txt`'i olan bilinen dizinleri kendisi ekler. |
| Test, bağımsız referans | Türlerin birim testi; `check_arch.py` için kural başına bir ihlal örneği (yasak bağımlılık yönü dahil); SIMD yardımcıları skaler eşle karşılaştırılır. SIMD yardımcılarının testi `aarch64-cross` preset'iyle `qemu-aarch64-static` altında da koşar. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `dev`, `release`, `asan`, `tsan`, `coverage`, `fuzz` ve `aarch64-cross` temiz derlenir; `GSTACK_ENABLE_UHD=OFF`, `GSTACK_ENABLE_ZMQ=OFF` ve `GSTACK_ENABLE_CUDA=OFF\|HOST` ile derleme tamamlanır |

#### C1 · Bellek havuzu, tampon ve halkalar

| | |
|---|---|
| Amaç | Kilitsiz veri yolunun tek ortak yapı taşı: havuz, başvuru sayaçlı tampon, SPSC halka, `Notifier`. |
| Yazar | `src/common/buffer/`, `tests/common/buffer/` |
| Bağımlı | B1 |
| Belge | `platform.md` 2.5, 4.1, 4.2; `phy.md` 6.1; `ran-protocols.md` 9.1; `orin-nx.md` 4.2 |
| Arayüz | `BufferPool`, `BufferPtr` (`share`, `release`, `adopt`), `BufferRef`, `BufferView`, `MappedRegion`, `SpscRing<T, N>`, `Notifier` |
| Test, bağımsız referans | Rastgele işlem dizileri, kilitli basit bir modelle adım adım karşılaştırılır; 200 000 turluk ping-pong ve 3 bekleyenli `Notifier` (`platform.md` Ek A.4). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 (bu madde C4 bitince kapanır) · bağımsız denetim kapandı. Dolu halka, boş havuz, çift bırakma (`GSTACK_BUFFER_CHECK` 0 ve 1) ve sızıntı testleri var; uyandırma kaybı 0 |

#### C2 · Yapılandırma ve zaman

| | |
|---|---|
| Amaç | YAML yapılandırma katmanı ile slot saati ve zamanlayıcı çarkı. |
| Yazar | `src/common/config/`, `src/common/time/`, `tests/common/config/`, `tests/common/time/` |
| Bağımlı | B1 |
| Belge | `platform.md` 2.5, 3.3, 4.7, 4.10; `core-network.md` 2.7 |
| Arayüz | `ConfigNode`, `bind()`, `SampleTime`, `SlotPoint`, `SlotClock`, `TimerWheel` (örnek zamanından veya `CLOCK_MONOTONIC`'ten beslenir) |
| Test, bağımsız referans | Bilinmeyen anahtar, birim, aralık ve zorunluluk hataları dosya ve satırla; çark, sıralı liste modeliyle karşılaştırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 (bu madde C4 bitince kapanır) · bağımsız denetim kapandı. Çarkta 10⁶ rastgele kur/iptal/ilerlet işleminde modelle fark 0 |

#### C6 · Kripto çekirdekleri

| | |
|---|---|
| Amaç | NEA0–2, NIA0–2 ve KDF; gNB PDCP'si ile çekirdek ağın NAS'ı aynı kodu kullanır. |
| Yazar | `src/common/crypto/`, `tests/common/crypto/` |
| Bağımlı | B1 |
| Belge | `ran-protocols.md` 4.4, 10.4; `core-network.md` 3.2, 3.4, 9.1; `platform.md` 5; `orin-nx.md` 5 |
| Arayüz | `ICipher`, `IIntegrity` (`mac4` dahil), HMAC-SHA-256 KDF; yol seçimi: taşınabilir, AES-NI, VAES, Arm Crypto (`aes_armce.cpp`, `snow3g_armce.cpp`) |
| Test, bağımsız referans | Bağımsız referans: TS 33.401 C.1, C.2, C.4 ve TS 35.217 vektörleri; NEA2/NIA2 için OpenSSL ile 20 000 rastgele paket. Arm yolu `qemu-aarch64-static` altında aynı testten geçer. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 (bu madde C4 bitince kapanır) · bağımsız denetim kapandı. Vektörlerin tamamı ve rastgele karşılaştırma bit bit eşit; dört yol aynı sonucu verir; kıyaslama kaydedildi |

#### C7 · ASN.1 üretimi ve sarmalayıcı

| | |
|---|---|
| Amaç | RRC (UPER) ve NGAP (APER) kodunu üretmek ve tek sarmalayıcıyla sunmak. |
| Yazar | `scripts/fetch_asn1.py`, `src/common/asn1/`, `tests/common/asn1/`, `tests/fuzz/asn1/`, `tests/vectors/asn1/`, `tests/reference/asn1/` |
| Bağımlı | B1 |
| Belge | `ran-protocols.md` 8, 13.2; `platform.md` 6.3 |
| Arayüz | `asn1::Ptr<T>`, `decode_uper/aper`, `encode_uper/aper`, kısıt denetimi, `UnknownValues`, `read_ngap_envelope()`; `rrc_` ve `ngap_` üretilmiş türler |
| Test, bağımsız referans | Bağımsız referans: pycrate ile kodlanmış 34 mesaj: çöz → denetle → yeniden kodla → bayt eşitliği; Rel-18 içerikli 10 mesaj: çözülür, bilinmeyen değerler bildirilir. Vektörler depodadır, test pycrate istemez. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 34/34 bayt eşit; bulandırma 60 s, çökme 0; üretilen kod ve ASN.1 metni depoda değil |

#### T5 · Bağımsız karşı uçların derlenmesi

| | |
|---|---|
| Amaç | Birlikte çalışma testlerinin karşı uçlarını ve referans verisini root'suz, sabit sürümden kurmak. |
| Yazar | `scripts/test/peers/` |
| Bağımlı | — |
| Belge | `ran-protocols.md` 13.3; `core-network.md` 9.3; `phy.md` 8.1 |
| Arayüz | `fetch_peers.sh`: OAI nrUE ve `nr_pucchsim` (asn1c ve SIMDe ile), UERANSIM 3.4.0, PacketRusher 2.0.0 (`userspace` arka ucu, Go araç takımı dahil), Sionna (sanal ortamda) ve test verisi, Open5GS 2.8.0 ve free5GC 4.3.0 (MongoDB ile). Kurulum yeri kullanıcının verdiği dizindir (`-d` veya `GSTACK_PEERS_DIR`); depo içindeyse git'in yok saydığı bir yer olmalıdır |
| Test, bağımsız referans | Her indirmenin commit'i veya SHA-256'sı denetlenir; her program `unshare -Urn` içinde açılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Hepsi root'suz derlenir; root isteyen tek parça free5GC UPF'sinin `gtp5g` çekirdek modülüdür (H2). Dış kod depoya girmez |

#### C4 · Gerçek zaman thread'leri ve denetim araçları

| | |
|---|---|
| Amaç | Thread planını YAML'dan okuyup uygulamak, konak ayarlarını denetlemek, RT yasaklarını yakalayan kancayı sağlamak. |
| Yazar | `src/common/rt/` (`rt_path.h` dahil), `src/tools/rt_probe/`, `tests/common/rt_guard/`, `tests/common/rt/`, `configs/host/i7-1355u.yaml`, `scripts/host/rt.sh`, `scripts/host/boot/`, `scripts/host/systemd/gstack-rt.service` |
| Bağımlı | C1, C2 |
| Belge | `platform.md` 2.4, 2.7, 2.8, 4.9, 8.2, 9 |
| Arayüz | `rt::Thread`, `ThreadPlan`, `rt::check_host()`, `gstack-rt-probe`, `GSTACK_RT` işareti (`rt_path.h`, bağımsız başlık; `platform.md` 8.2), thread başlangıç kancası (`log::attach_thread` buna bağlanır), `rt_guard` (`LD_PRELOAD`: `malloc` ve bloklayan `pthread` çağrısı RT thread'inde testi düşürür), `rt.sh {check\|apply\|revert}` |
| Test, bağımsız referans | Planın geçersiz her biçimi reddedilir; açılan thread'in politika, öncelik ve maskesi `/proc`'tan okunur; `rt_guard` bilerek yapılan ihlali yakalar. `rt.sh apply` koşulmaz (H3). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. `rt.sh check` root'suz çalışır ve sapmaları listeler; `strict`, `relaxed` ve `off` kipleri testli; C1, C2 ve C6'nın testleri `rt_guard` altında yeniden koşar |

#### C8 · GTP-U codec'i ve SCTP taşıması

| | |
|---|---|
| Amaç | gNB ve UPF'nin ortak GTP-U başlık codec'i ile N2'nin SCTP sarmalayıcısı. |
| Yazar | `src/common/gtpu/`, `src/common/sctp/`, `tests/common/gtpu/`, `tests/common/sctp/`, `tests/fuzz/gtpu/` |
| Bağımlı | C1 |
| Belge | `ran-protocols.md` 7.1, 7.3, 10.4; `core-network.md` 6.4, 7.2 |
| Arayüz | GTP-U başlık, uzantı zinciri ve PDU Session Container codec'i; `ISctpTransport` (istemci ve sunucu) |
| Test, bağımsız referans | TS 29.281 ve TS 38.415 bit tablolarından elle kurulmuş örneklerle bayt eşitliği; `unshare -Urn` içinde SCTP kopma ve yeniden bağlanma. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Bulandırma 60 s, çökme 0; PPID 60 ve akış numaraları doğrulandı |

#### C3 · Günlük, metrik, izleme

| | |
|---|---|
| Amaç | RT thread'lerinden biçimlendirmesiz günlük, sayaç ve iz kaydı. |
| Yazar | `src/common/log/` (`config_log.h` dahil), `src/common/config/`'de yalnız `secret()` ve `effective()`, `src/common/metrics/`, `src/common/trace/`, `scripts/dev/trace2perfetto.py`, `tests/common/log/`, `tests/common/metrics/`, `tests/common/trace/` |
| Bağımlı | C1, C2, C4 |
| Belge | `platform.md` 4.4, 4.5, 4.6, 4.7 (etkin yapılandırma), 4.8 |
| Arayüz | `GSTACK_LOG`, `log_config` (etkin yapılandırma; gizli anahtar `***`), ölümcül hata işleyicisi, `Counter`, `Gauge`, `Histogram`, `trace::begin/end/instant`; JSON Lines ve Unix soketi çıktısı |
| Test, bağımsız referans | C4'ün kancasıyla thread'in halkasının kendiliğinden açılması; çok thread'li yazma; dolu halkada düşen kayıt sayısı; `log_config` okunan her anahtarı varsayılanlarıyla, bir kez ve okunma sırasıyla yazar, `source` doğrudur, gizli anahtarın değeri hiçbir çıktıda görünmez; üretilen iz dosyası Perfetto JSON şemasıyla denetlenir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. İz olayı ≤ 20 ns (hedef) ölçüldü ve kaydedildi |

#### C5 · Yürütücüler ve LDPC işçi havuzu

| | |
|---|---|
| Amaç | `Executor` ailesi ve tahmini bitişe göre atama yapan `WorkerPool`. |
| Yazar | `src/common/exec/`, `tests/common/exec/` |
| Bağımlı | C1, C4 |
| Belge | `platform.md` 4.3; `phy.md` 5.4 |
| Arayüz | `InplaceTask`, `Executor`, `SerialExecutor`, `InlineExecutor`, `JoinCounter`, `WorkerPool` (`set_calendar`, gruplarla ve atama yapmadan `estimate`, `submit`, `execute`, `report_ratio`) |
| Test, bağımsız referans | Bağımsız referans: testte ayrı yazılmış 1 µs adımlı benzetim; atama kararları ve bitiş süreleri onunla karşılaştırılır, `phy.md` 5.4 tablosunun satırları yeniden üretilir. `estimate`: iki slotluk gruplarda (ikincisi ileri hazır anlı) her grubun bitişi, aynı grupların boş havuza gönderilmesiyle bulunan atamanın bitişine eşittir; `from_idle` kuyruğu yok sayar; atama, takvim ve kuyruk değişmez. Kuyruk protokolü (5.4, beş adım; bırakılan iş ve çalanın okuduğu atomik kopyalar dahil) TSan altında 600 000 işle sınanır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Her iş tam bir kez çalışır; çalma, ölçülen hız oranı ve uyku kuralı testli; `min_cycles` ve `deadline_ns` ile: kendisinde sığmayan işi sahip, sığdırabilen işçi varken bırakır, hiçbirinde sığmayan iş yine tam bir kez çalışır; tam çevrimi süre sınırını aşan ama en azı sığan iş çalınabilir; tamamlanma, işçi başına SPSC halkayla gönderene döner; kuyruk dolunca `submit` hiçbir işi almadan `false` döner; işçisiz (`stepped`) kipte sonuç belirlenimci ve `estimate` her grup için şimdiki anı verir; `estimate` süresi CPU 0'da, 2 grup · 14 işte ≤ 1 µs (hedef; ölçülen taslak 0,5) |

### Dalga 2: arayüzler, yazılım radyo kanalı, ilk referans

#### A1 · L1 arayüzleri

| | |
|---|---|
| Amaç | L1–L2 arayüzünü tek seferde dondurmak; bütün PHY paketleri yalnızca buna bağlanır. |
| Yazar | `src/phy/CMakeLists.txt`, `src/phy/api/`, `src/phy/common/`, `src/phy/ldpc/decoder.h`, `src/phy/ldpc/ul_plan.h`, `src/phy/processor/queues.h`, `tests/phy/api/`, `tests/phy/ul_plan/` |
| Bağımlı | C1, C2; yalnız `ldpc/decoder.h` için C5 (`Task`, `Executor`) |
| Belge | `phy.md` 1.3, 4.1, 6, 7 |
| Arayüz | `phy/api` (6.1 halkaları, 6.3 türleri, 6.5 `L1`, `L1Ports`, `L1Options`), `LdpcDecoder` arayüzü (4.1), ortak yineleme planı `plan_ul` ve `raise_ul` (4.1), kaynak ızgarası, `CpuL1` içi halka türleri |
| Test, bağımsız referans | `static_assert` boyut ve kopyalanabilirlik denetimleri; frekans bağıntıları `phy.md` 1.3 örnek tablosuyla (6 satır) sınanır. Plan işlevi: testte ayrı yazılmış iki süre ölçütü (en erken bitene atama; sıralı GPU) ve (4…8)² taramasıyla, `phy.md` 8.2'deki ölçütle. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Başlıklar tek başına derlenir; belge ile başlık arasında fark yok; CMake bağımlılık yönünü zorlar |

#### A2 · Çekirdek ağ arayüzleri ve veritabanı şeması

| | |
|---|---|
| Amaç | NF modüllerinin birbirini gördüğü tek yer olan arayüzleri ve SQL şemasını dondurmak. |
| Yazar | `src/core/CMakeLists.txt`, `src/core/types.h`, `src/core/ausf/api.h`, `src/core/udm/api.h`, `src/core/amf/api.h`, `src/core/smf/api.h`, `src/core/pcf/api.h`, `src/core/upf/api.h`, `src/core/dia/api.h`, `src/core/security/api.h`, `src/core/udm/schema.sql`, `tests/core/fakes/` |
| Bağımlı | B1 |
| Belge | `core-network.md` 5, 8.1, 8.2; `ims.md` 6.5, 9 |
| Arayüz | Ortak türler; `Udm`, `ImsSubscriberData`, `Ausf`, `Smf`, `AmfN1N2`, `PolicyAuthorization`, `SmPolicyControl`, `SmPolicySink`, `AfEventSink`, `ImsStateSink`, `ImsDeregistration`, `UserPlane`, `UpReportSink`, `AkaAlgorithm`, `NasSecurityContext`; her biri için sahte gerçekleme |
| Test, bağımsız referans | Şema kısıtlarının her biri için bir ret örneği (SQLite 3.37.2). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Bağımlılık yönü CMake ile zorlanır; sahteler derlenir |

#### F1 · Radyo arayüzü, `ChannelHub`, dosya sürücüsü

| | |
|---|---|
| Amaç | Donanımsız çalışmanın temeli: adımlı ve gerçek zamanlı kipte N uçlu yazılım radyo kanalı. |
| Yazar | `src/radio/CMakeLists.txt`, `src/radio/api/`, `src/radio/loopback/`, `src/radio/file/`, `configs/radio/loopback.yaml`, `configs/radio/file.yaml`, `tests/radio/loopback/`, `tests/radio/file/` |
| Bağımlı | C1, C2 |
| Belge | `platform.md` 3.1, 3.2, 3.3 |
| Arayüz | `Radio`, `RadioConfig`, `TxChunk`, `RxResult`, `make_radio()`, `RadioEnv`, `ChannelHub` ve `ChannelLink` (gecikme, kazanç, CFO, AWGN, `erase_probability`) |
| Test, bağımsız referans | Gecikme, kazanç ve CFO çapraz korelasyonla geri ölçülür; AWGN'nin gücü ve dağılımı kuramsal değerle karşılaştırılır; silinen blok oranı istenen olasılıkla eşleşir; aynı tohum aynı örnekleri verir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. `stepped` sonuç makine hızından ve thread sayısından bağımsız |

#### T1 · Bağımsız referans: kodlama, diziler, OFDM

| | |
|---|---|
| Amaç | Üretim kodunu görmeden, yalnızca standart metninden Python ile ikinci gerçekleme ve test vektörü biçimi. |
| Yazar | `tests/reference/common/`, `tests/reference/coding/`, `tests/reference/sequences/`, `tests/reference/ofdm/`, `tests/vectors/coding/`, `tests/vectors/sequences/`, `tests/vectors/ofdm/`, `tests/vectors/io/` |
| Bağımlı | B1, T5 |
| Belge | `phy.md` 1.4, 2.1, 4, 4.4, 5.2, 8.1, 8.2 |
| Arayüz | Vektör dosya biçimi ve C++ okuyucusu; CRC, bölütleme, LDPC ve Polar kodlama, rate matching, kısa blok, Gold, PSS/SSS, düşük PAPR, Zadoff-Chu, modülasyon, OFDM + faz telafisi vektörleri |
| Test, bağımsız referans | Dış referans: TS 38.104 Ek A FRC tabloları; Sionna `tb_refs`, LDPC üreteç matrisleri, Polar ve DMRS vektörleri (T5). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. P1–P7 yazarlarından farklı bir geliştirici yazdı; FRC yüklerinin 10/10'u ve Sionna vektörlerinin tamamı eşit; Sionna karşılaştırması olmadan paket kapanmaz; üretim betiği aynı girdide aynı dosyayı verir |

#### T4 · LDPC hata oranı ve çevrim ölçümü

| | |
|---|---|
| Amaç | Tasarımda kullanılan deneme çözücüsünü ve ölçüm programını kalıcı kıyaslamaya çevirmek. |
| Yazar | `tests/bench/ldpc/` |
| Bağımlı | B1 |
| Belge | `phy.md` 4.1, 5.3, 5.4; `platform.md` 7.1 |
| Arayüz | `bench_ldpc_bler` (yineleme sayısı × aktif satır × SNR), `bench_ldpc_cycles` (CB başına çevrim, işçi CPU'ları ve komşu yük seçilir); çözücü değiştirilebilir parametredir |
| Test, bağımsız referans | Kod tablosu TS 38.212'den P2'den ayrı ayrıştırılmıştır; P2 bitince iki tablo karşılaştırılır. Deneme çözücüsü taban olarak kalır. Başlangıç kodu geliştiriciye ayrıca verilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `phy.md` 5.3'teki BLER ve çevrim tabloları yeniden üretilir; fark varsa belgeye yazılır |

#### R14 · Anahtar yenileme durum taraması

| | |
|---|---|
| Amaç | Yeniden kurma ve anahtar yenileme protokolünün durum uzayı tarayıcısını depo testi yapmak. |
| Yazar | `tests/ran/handshake_model/` |
| Bağımlı | B1 |
| Belge | `ran-protocols.md` 9.5, 9.5.1 |
| Arayüz | `test_handshake_model` (küçük yapılandırmalar, `unit`), `handshake_scan` (tam tarama ve rastgele yürüyüş; yalnızca yerel, elle başlatılır: en büyük tam tarama 8,8 GB bellek ve yaklaşık 12 dakika ister) |
| Test, bağımsız referans | Denetçi, bilerek bozulan kurallarla sınanır: 9.5.1 tablosundaki 34 bozmanın hepsi bulunur. Başlangıç kodu geliştiriciye ayrıca verilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 9.5.1 tablosundaki durum ve geçiş sayıları yeniden üretilir, ihlal 0; protokol değişirse önce bu test güncellenir |

#### K22 · SIP istemcisi: `ims_client`

| | |
|---|---|
| Amaç | Telefonun IMS yanını taklit eden, IPsec kuran istemci. |
| Yazar | `tests/ims/client/` |
| Bağımlı | B1 |
| Belge | `ims.md` 2.1, 2.3, 2.4, 2.5, 3.2, 3.3, 6.7, 10.1 |
| Arayüz | AKA (kendi MILENAGE'ı), XFRM SA'ları, kayıt, yenileme, `reg` aboneliği, arama (100rel, precondition), RTP üretme ve ölçme |
| Test, bağımsız referans | AKA, TS 35.208 setleriyle; mesajlar `ims.md` 2.3'ün satırlarıyla ve elle yazılmış SIP yanıtlarıyla sınanır. Kamailio ile K16'da. Başlangıç kodu geliştiriciye ayrıca verilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `src/core/security` kullanılmaz; AUTS'un üç biçimi üretilebilir; `unshare -Urn` içinde koşar |

#### K23 · Sahte Diameter ucu ve SIPp senaryoları

| | |
|---|---|
| Amaç | Kamailio'yu çekirdeksiz süren Rx/Cx sunucusu ve test numarası. |
| Yazar | `tests/ims/fake_diameter/`, `tests/ims/sipp/` |
| Bağımlı | B1 |
| Belge | `ims.md` 6.5, 6.7, 10.1 |
| Arayüz | Cx ve Rx yanıtlayıcısı (ret, ASR ve RTR üretir); REGISTER, arama ve RTP yankısı senaryoları |
| Test, bağımsız referans | AVP düzeni TS 29.229 ve TS 29.214 tablolarından elle kurulmuş baytlarla. Başlangıç kodu geliştiriciye ayrıca verilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. SIPp kısmı H1'i (`sip-tester`) bekler; `src/core/dia` kullanılmaz, K15 yazarından farklı bir geliştirici yazdı |

#### A3 · RAN arayüzleri ve sahteleri

| | |
|---|---|
| Amaç | L2–L3 arayüzünü dondurmak ve her katmanın karşısına takılacak sahteleri vermek. |
| Yazar | `src/ran/CMakeLists.txt`, `src/ran/api/`, `tests/ran/api/`, `tests/ran/fakes/` |
| Bağımlı | A1, C1, C2 |
| Belge | `ran-protocols.md` 1, 10, 12; `phy.md` 6.3 |
| Arayüz | `ran/api` türleri, halkaları ve soyut sınıfları; sahte L1, sahte RLC, sahte RRC, sahte NGAP |
| Test, bağımsız referans | `static_assert` denetimleri; sahte L1, `phy.md` 6.2'nin "tam bir sonuç" kuralını kendi testinde kanıtlar. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Başlıklar tek başına derlenir; belge ile başlık arasında fark yok; modüller birbirinin iç başlığını göremez |

### Dalga 3: yapı taşları

#### P1 · Diziler

| | |
|---|---|
| Amaç | L1'in tüm dizi üreteçleri. |
| Yazar | `src/phy/sequences/`, `tests/phy/sequences/` |
| Bağımlı | A1, T1 |
| Belge | `phy.md` 2.1, 3.2, 3.4, 4.3, 7 |
| Arayüz | Gold (sıçramalı başlangıç), PSS/SSS, DMRS dizileri, düşük PAPR, Zadoff-Chu ve DFT'si |
| Test, bağımsız referans | T1 vektörleri; Sionna `reference_dmrs_*` (fark < 1e-5). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Tüm N_ID ve c_init uç değerleri testli |

#### P2 · CRC ve üretilmiş kod tabloları

| | |
|---|---|
| Amaç | CRC çekirdekleri ile LDPC ve Polar tablolarının betikle üretimi. |
| Yazar | `src/phy/crc/`, `src/phy/ldpc/tables/`, `src/phy/ldpc/row_set.h`, `src/phy/polar/tables/`, `tests/phy/crc/`, `tests/phy/tables/` |
| Bağımlı | A1, T1 |
| Belge | `phy.md` 4.1, 4.2, 4.3; `platform.md` 5, 8.1 |
| Arayüz | CRC24A/B/C, 16, 11, 6; BG1/BG2 kaydırma tabloları, Polar güvenilirlik dizisi, serpiştirme desenleri; üreten betikler; etkin satır kümesi `received_rows`, `count_rows` (`phy.md` 4.1) |
| Test, bağımsız referans | T1 vektörleri; tabloların yapısal denetimi (`phy.md` 4.1: kenar sayısı 316 ve 197, birim matris sütunları; 4.2: permütasyon). `received_rows`, testte bit bit sayan ayrı hesapla: iki BG, 28 MCS, dört RV. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Tablolar elle değiştirilmedi, betik aynı dosyayı yeniden üretir |

#### P3 · Modülasyon ve yumuşak demodülasyon

| | |
|---|---|
| Amaç | QPSK–256QAM eşleyici ve max-log LLR üretici. |
| Yazar | `src/phy/modulation/`, `tests/phy/modulation/` |
| Bağımlı | A1, T1 |
| Belge | `phy.md` 3.3, 4.3 |
| Arayüz | `map(bits) → cf32`, `demap(cf32, σ²) → int8` |
| Test, bağımsız referans | T1 vektörleri; LLR, testte ayrı yazılmış kayan noktalı max-log hesabıyla karşılaştırılır; fark nicemleme adımını aşmaz. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Dört Q_m ve hizasız uzunluklar testli |

#### P4 · OFDM modülatör ve demodülatör

| | |
|---|---|
| Amaç | FFTW sarmalayıcı, CP, faz telafisi, güç ölçeği, `cs16` dönüşümü. |
| Yazar | `src/phy/ofdm/`, `tests/phy/ofdm/` |
| Bağımlı | A1, T1 |
| Belge | `phy.md` 1.2, 1.4, 2.5, 3.1; `platform.md` 1.3 |
| Arayüz | `OfdmModulator`, `OfdmDemodulator` (sembol sembol), `tx_active` maskesi |
| Test, bağımsız referans | T1 vektörleri; EVM, TS 38.104 Tablo 6.5.2.2-1 sınırlarıyla. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 20 ve 40 MHz'te vektör farkı testte yazılı sınırda; kırpma sayacı testli |

#### T2 · Bağımsız referans: DL kanalları

| | |
|---|---|
| Amaç | SSB, PDCCH, PDSCH ve CSI-RS vericisinin Python ikinci gerçeklemesi. |
| Yazar | `tests/reference/downlink/`, `tests/vectors/downlink/` |
| Bağımlı | T1 |
| Belge | `phy.md` 2.1, 2.2, 2.3, 2.4, 8.1 |
| Arayüz | Izgara düzeyinde DL vektörleri: DMRS konumları, rate matching, VRB→PRB'nin üç durumu, NR-FR1-TM içerikleri |
| Test, bağımsız referans | Dış referans: Sionna `tb_refs`; TS 38.141-1 4.9.2 test modeli tanımı. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Sionna karşılaştırması geçer; P10 ve P11 yazarlarından farklı bir geliştirici yazdı |

#### T3 · Bağımsız referans: UL vericileri ve çözücüler

| | |
|---|---|
| Amaç | UE vericisinin ve yavaş, kayan noktalı çözücülerin Python ikinci gerçeklemesi. |
| Yazar | `tests/reference/uplink/`, `tests/reference/decoders/`, `tests/vectors/uplink/`, `tests/vectors/decoders/` |
| Bağımlı | T1 |
| Belge | `phy.md` 3.2, 3.3, 3.4, 4.4, 8.1, 8.2 |
| Arayüz | PUSCH (UCI bindirme ve yer tutucular dahil), PUCCH F0/F1/F2, PRACH A2/B4 örnekleri; LDPC BP ve Polar SC çözücü |
| Test, bağımsız referans | Dış referans: Sionna PUSCH yapılandırmaları (T5). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Sionna karşılaştırması geçer; P6–P9, P12, P13 ve S3 yazarlarından farklı bir geliştirici yazdı |

#### F2 · Sönümlemeli kanal

| | |
|---|---|
| Amaç | `ChannelHub`'a TS 38.104'ün sönümleme profillerini eklemek; L1 başarım testlerinin kanalı. |
| Yazar | `src/radio/loopback/fading/`, `tests/radio/fading/` |
| Bağımlı | F1 |
| Belge | `platform.md` 3.2; `phy.md` 8.4 |
| Arayüz | `ChannelLink::tdl_profile` ve `doppler_hz`: TDLA30, TDLB100, TDLC300; testte 1 ve 2 alıcı anten (düşük korelasyon) |
| Test, bağımsız referans | Güç profili ve Doppler spektrumu TS 38.104 Ek G.2 değerleriyle karşılaştırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Ortalama güç sapması ≤ 0,1 dB (hedef); aynı tohum aynı kanalı verir |

#### F5 · OAI nrUE için ZMQ köprüsü

| | |
|---|---|
| Amaç | Bağımsız UE'yi `ChannelHub`'a bağlamak. |
| Yazar | `src/radio/zmq/`, `configs/radio/zmq.yaml`, `tests/radio/zmq/` |
| Bağımlı | F1 |
| Belge | `platform.md` 3.2, 3.3, 6.1; `ran-protocols.md` 13.3, 13.4 |
| Arayüz | UE başına bir REQ/REP çifti; DL bütün uçlara kopyalanır, UL toplanır; kayıp, kazanç ve gecikme `ChannelHub`'tan gelir |
| Test, bağımsız referans | Karşı uç testte ayrı süreçtir ve Bölüm 5'teki davranışı konuşur; gerçek nrUE ile I3'te. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. `GSTACK_ENABLE_ZMQ=OFF` ile derleme tamamlanır; iki uçla 10⁵ slot kayıpsız |

#### F3 · UHD sürücüsü

| | |
|---|---|
| Amaç | B206mini-i için akış, burst, hata işleme ve sc12 dönüştürücü; aygıtsız derlenip sınanır. |
| Yazar | `src/radio/uhd/`, `src/tools/radio_probe/`, `configs/radio/b206mini.yaml`, `tests/radio/uhd/`, `tests/hw/radio/` |
| Bağımlı | F1, C4 |
| Belge | `platform.md` 1.2, 1.3, 1.4, 2.4, 3.4, 4.10 |
| Arayüz | `uhd` sürücüsü, `sc12_avx2.cpp`, `gstack-radio-probe`; `configs/radio/b206mini.yaml`'da `fs` başına `delivery_delay_ns` anahtarı ve onu ölçen kip (`platform.md` 4.10: L_min / 2, en az 19 200 ns; bölüştürme hatasını da yazar). `transmit` burst içinde `late` dönerken T(n) damgalı, `end_of_burst` taşıyan tek örneklik sıfır paketi gönderir; slot n + 1 yeni burst'tür ve `tx_lead` sıfırlarıyla T(n + 1) − `tx_lead`'de başlar: `late` yalnız slot n'i kaybettirir (`platform.md` 1.3) |
| Test, bağımsız referans | Dönüştürücü, UHD'nin kendi çekirdeğiyle rastgele örneklerde bit bit karşılaştırılır; olay işleme sahte UHD akışıyla sınanır. `delivery_delay_ns` ölçümü, gecikmesi bilinen sahte akışta 5 µs adım içinde doğru L_min'i bulur. Donanım testi H5'tedir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Sahte akışta taşma, geç paket ve sıra hatası `platform.md` 1.3 tablosundaki gibi sonuçlanır; geç slottan sonraki slot, sonlandırma paketi `UNDERRUN`'dan önce ve sonra varınca ilk örneğinden yayınlanır |

#### F4 · Radyo ön ucu ve slot tiki

| | |
|---|---|
| Amaç | `radio-rx`, `radio-tx`, `radio-evt` gövdeleri; hücrenin zaman tabanı ve radyo durum makinesi. |
| Yazar | `src/gnb/CMakeLists.txt`, `src/gnb/front_end/`, `tests/gnb/front_end/` |
| Bağımlı | F1, A1, C4 |
| Belge | `platform.md` 1.3, 2.5, 2.6, 3.3, 3.5; `phy.md` 6.1, 6.4, 6.5 |
| Arayüz | Örnek halkaları, `ind_slot` üreticisi (tikin tek yeri), yayın kesim noktası ve `ind_tx` (`SlotMissed`), `radio_state`; `start(first_rx)` döndükten sonra, `radio-*` thread'leri başlamadan önce bir kez `clock.observe(first_rx + spp)` (`platform.md` 3.5), aygıt yeniden açılınca yinelenir. Yeniden açma aynı `Radio` nesnesinde `stop`, `open`, `start`'tır. Adımlı kip (`platform.md` 3.3): yayını olmayan slot da `transmit`'e verilir; ilk tikin hedefinden önceki slotlar beklemeden sessiz gönderilir, yoksa açılış kilitlenir; olaylar döngüde `wait_event(…, 0)` ile çekilir; kapanışta bekleyen `receive`'i `stop` bitirir |
| Test, bağımsız referans | Sahte sürücüyle geç veri, taşma ve 6 slotluk gecikme; beklenen tik dizisi testte elle yazılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Tik atlanmaz ve yinelenmez; ilk `observe`'dan önce ve veri gelmeden tik üretilmez; `tx_cutoff_us` aşılınca sıfır slot gönderilir ve `SlotMissed` tam bir kez yazılır; `platform.md` 3.5'teki olay dizileri sanal zamanla yinelenir |

#### R1 · MAC PDU ve tablolar

| | |
|---|---|
| Amaç | MAC alt başlık, CE ve RAR codec'i; MCS, TBS, CQI, BSR, TDD/K1/K2 tabloları. |
| Yazar | `src/ran/mac/pdu/`, `src/ran/mac/tables/`, `tests/ran/mac_pdu/`, `tests/ran/mac_tables/`, `tests/fuzz/mac_pdu/` |
| Bağımlı | A3 |
| Belge | `ran-protocols.md` 2.2, 2.7, 2.8, 2.9, 13.1; `phy.md` 5.2 |
| Arayüz | PDU ayırıcı ve kurucu, `tbs()`, `tbs_lbrm()`, K1/K2/`pusch_due` tabloları |
| Test, bağımsız referans | TBS: `phy.md` 5.2'deki 10 FRC yükü; PDU: TS 38.321 biçimlerinden elle kurulmuş örnekler. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. FRC 10/10; bulandırma 60 s, çökme 0; K1/K2 tablosu `ran-protocols.md` 2.2 ile aynı |

#### R2 · DCI

| | |
|---|---|
| Amaç | DCI 0_0, 0_1, 1_0, 1_1 kodlama, boy hizalama ve CCE karma işlevi. |
| Yazar | `src/ran/mac/dci/`, `tests/ran/dci/`, `tests/ran/dci_rrc/` |
| Bağımlı | A3 |
| Belge | `ran-protocols.md` 2.4; `phy.md` 2.2 |
| Arayüz | `DciSizes`, `pack_*()`, `unpack_*()`, `cce_candidates()` |
| Test, bağımsız referans | Alan sırası ve bitler, TS 38.212 7.3.1'den elle kurulmuş örneklerle (biçim başına en az iki, 20 ve 40 MHz) karşılaştırılır; boylar 7.3.1.0 adımlarıyla testte ayrı hesaplanır; karma işlevi TS 38.213 10.1 formülüyle. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 20 ve 40 MHz'te C-RNTI için en çok 3 boy; kesilen frekans alanında yalnızca kodlanabilen RIV |

#### R3 · RLC AM

| | |
|---|---|
| Amaç | Slot bağlamında çalışan RLC AM varlığı. TM yazılmaz (`ran-protocols.md` 3.1). |
| Yazar | `src/ran/rlc/`, `tests/ran/rlc/`, `tests/fuzz/rlc/` |
| Bağımlı | A3 |
| Belge | `ran-protocols.md` 3, 9.4, 10.4 |
| Arayüz | `IRlcFactory`, `IRlcEntity` (am), `reestablish()`; `IRlcSink::on_sdu` = `false` iken onaylamama |
| Test, bağımsız referans | Kayıp, sıra bozulması ve yineleme altında veri bütünlüğü; durum değişkenleri TS 38.322'den yazılmış ayrı bir denetçiyle her adımda karşılaştırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 10⁶ SDU'da kayıp ve yineleme 0; bulandırma 60 s |

#### R4 · PDCP

| | |
|---|---|
| Amaç | SRB ve DRB PDCP göndericisi, alıcısı, durum raporu, yeniden kurma. |
| Yazar | `src/ran/pdcp/`, `tests/ran/pdcp/`, `tests/fuzz/pdcp/` |
| Bağımlı | A3, C6 |
| Belge | `ran-protocols.md` 4.1, 4.2, 4.3, 4.4, 4.5, 9.2, 9.3 |
| Arayüz | `IPdcpTx`, `IPdcpRx` |
| Test, bağımsız referans | Şifreli PDU, OpenSSL ile testte ayrı kurulan örnekle bayt bayt karşılaştırılır; COUNT sarması, sıralama, bütünlük hatası. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. MAC-I'nin şifreli olduğu doğrulandı; bulandırma 60 s |

#### R5 · SDAP ve N3 uç noktası

| | |
|---|---|
| Amaç | QFI ↔ DRB eşlemesi ile gNB'nin GTP-U ucu. |
| Yazar | `src/ran/sdap/`, `src/ran/gtpu/`, `tests/ran/sdap/`, `tests/ran/gtpu/` |
| Bağımlı | A3, C8 |
| Belge | `ran-protocols.md` 5, 7.3 |
| Arayüz | SDAP varlığı, `IN3Port`, tünel tablosu, yol denetimi (Echo) |
| Test, bağımsız referans | `unshare -Urn` içinde testte yazılmış basit bir GTP-U karşı ucu; Error Indication, Echo ve uzantı bildirimi. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Bilinmeyen TEID, eski nesil TEID ve izinsiz QFI sayılıp atılır |

#### R6 · RRC codec'i ve hücre bilgisi

| | |
|---|---|
| Amaç | ASN.1 ↔ iç yapı dönüşümü; MIB, SIB1, SI ve paging mesajları. |
| Yazar | `src/ran/rrc/codec/`, `src/ran/rrc/cell/`, `configs/gnb/`, `tests/ran/rrc_codec/`, `tests/ran/rrc_cell/`, `tests/vectors/rrc/` |
| Bağımlı | A3, C7 |
| Belge | `ran-protocols.md` 6.1, 8.3; `phy.md` 1.3 |
| Arayüz | RRC iç yapıları, MIB/SIB1/paging kodlayıcı, hücre yapılandırma denetimi |
| Test, bağımsız referans | İki SIB1, `ran-protocols.md` 6.1'e göre pycrate ile kurulmuş baytlarla karşılaştırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 20 ve 40 MHz SIB1 bayt eşit; geçersiz GSCN/CORESET0 üçlüsü başlatmayı durdurur |

#### R7 · NGAP codec'i

| | |
|---|---|
| Amaç | gNB'nin NGAP mesajları için ASN.1 ↔ iç yapı dönüşümü ve kritiklik kuralları. |
| Yazar | `src/ran/ngap/codec/`, `tests/ran/ngap_codec/`, `tests/vectors/ngap/` |
| Bağımlı | A3, C7 |
| Belge | `ran-protocols.md` 7.2, 8.3 |
| Arayüz | 7.2'deki yordamların iç yapıları, `CriticalityDiagnostics`; anlaşılmayan yordam için `read_ngap_envelope()` (8.3). `decode_aper`'a `UnknownValues` listesi hep verilir, `kRejectUnknown` kullanılmaz; listedeki değer kritiklikle işlenir, aralık ve uzunluk kullanmadan önce denetlenir |
| Test, bağımsız referans | pycrate ile kurulmuş mesajlar; eksik ve bilinmeyen IE, kök dışı değer ve bilinmeyen yordam için kritiklik tablosu. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 7.2'deki her mesaj iki yönde testli |

#### K1 · Çekirdek güvenlik modülü

| | |
|---|---|
| Amaç | Anahtar ağacı, MILENAGE, TUAK, SUCI çözme, NAS güvenlik bağlamı. |
| Yazar | `src/core/security/`, `tests/core/security/` |
| Bağımlı | A2, C6 |
| Belge | `core-network.md` 3, 9.1 |
| Arayüz | `AkaAlgorithm` (Milenage, Tuak), `NasSecurityContext`, SUCI Profil A/B, KDF ağacı |
| Test, bağımsız referans | Bağımsız referans: TS 35.207/208, 35.232/233, TS 33.501 C.4 vektörleri. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `core-network.md` 9.1'deki vektörlerin tamamı geçer; MAC karşılaştırması sabit zamanlı |

#### K2 · NAS codec'i

| | |
|---|---|
| Amaç | Tablo güdümlü 5GMM ve 5GSM codec'i. |
| Yazar | `src/core/nas/`, `tests/core/nas/`, `tests/fuzz/nas/` |
| Bağımlı | A2 |
| Belge | `core-network.md` 2.1, 2.2, 2.6 |
| Arayüz | 2.1'deki mesajların kodlayıcı ve çözücüsü, hata sınıfları |
| Test, bağımsız referans | Gidiş-dönüş; TS 24.501 8.2/8.3 tablolarından elle kurulmuş baytlar; pycrate'in NAS çözücüsüyle çapraz denetim; UERANSIM kayıtları I1'de eklenir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Her IE'nin alt ve üst uzunluğu testli; bulandırma 60 s, çökme 0; mesaj işlerken heap yok |

#### K3 · UPF

| | |
|---|---|
| Amaç | Tek thread'li kullanıcı düzlemi: DNN başına TUN, GTP-U, PDR/FAR/QER/URR, tamponlama. |
| Yazar | `src/core/upf/`, `tests/core/upf/`, `tests/bench/upf/` |
| Bağımlı | A2, C1, C4, C8 |
| Belge | `core-network.md` 6.3, 6.4, 6.5, 6.6, 6.8 |
| Arayüz | `UserPlane` |
| Test, bağımsız referans | `unshare -Urn` içinde TUN ↔ UDP; 6.3 ölçümü yinelenir; AMBR hızı `iperf3` benzeri sabit kaynakla ölçülür; tampon sırası. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `core-upf` F10: soket, TUN ve `epoll` dışında `rt_guard` ihlali 0 · bağımsız denetim kapandı. 6.3 hedef satırı kayıpsız; `EPERM` ve MTU denetimleri testli |

#### K4 · Abone deposu ve yönetim aracı

| | |
|---|---|
| Amaç | SQLite deposu, anahtar şifreleme, şema geçişi, `gstack-subscriber`. |
| Yazar | `src/core/udm/store/`, `src/tools/subscriber/`, `tests/core/udm_store/` |
| Bağımlı | A2 |
| Belge | `core-network.md` 3.3, 4.4, 5 |
| Arayüz | `SubscriberStore`, `gstack-subscriber` komutları |
| Test, bağımsız referans | `kill -9` ile kesilen SQN yazması; başka satıra taşınan şifreli değerin reddi; AES-256-GCM için NIST vektörü. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `kill -9` sonrası SQN geri gitmez; gizli değer hiçbir çıktıda ve günlükte yok |

#### K5 · PCF

| | |
|---|---|
| Amaç | Medya bilgisini PCC kuralına çevirme ve oturum bağlama. |
| Yazar | `src/core/pcf/`, `tests/core/pcf/` |
| Bağımlı | A2 |
| Belge | `core-network.md` 6.8, 8.2; `ims.md` 3.3, 6.5 |
| Arayüz | `PolicyAuthorization`, `SmPolicyControl`, `ImsStateSink` (PCF) |
| Test, bağımsız referans | TS 29.513 Tablo 7.2.3-1, 7.2.3-2 ve 7.3.3-1 satırları tablo testi olarak; girdi ve beklenen sonuç `ims.md` 3.3'teki örnek ve türevleridir (arama, iki yönde bekletme, oturum düzeyinde yön, `inactive`), C++ `AfSession` değerleri olarak yazılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Bağlanamayan oturum, izinsiz medya ve değişiklik reddi testli; ters etiketli ve iki portu aynı SDP doğru kurala çevrilir; `link_lost`'ta her AF oturumu için bir `session_terminated` |

#### K16 · Kamailio: derleme, yama, yapılandırma

| | |
|---|---|
| Amaç | Sabit commit'ten ve yirmi iki yamayla derlenen Kamailio; üç CSCF'nin betikleri ve birimleri. |
| Yazar | `configs/kamailio/`, `scripts/ims/`, `scripts/host/systemd/gstack-ims-pcscf.service`, `scripts/host/systemd/gstack-ims-icscf.service`, `scripts/host/systemd/gstack-ims-scscf.service`, `scripts/host/systemd/gstack-core.service.d/ims.conf`, `tests/ims/alg_select/`, `tests/ims/cscf/` |
| Bağımlı | K22, K23 |
| Belge | `ims.md` 2.3, 2.4, 2.5, 2.6, 3.2, 6; `platform.md` 6.3, 9; `core-network.md` 6.7 |
| Arayüz | `build_kamailio.sh` (commit `45d57b250b` + `scripts/ims/patches/`'teki yirmi iki yama, `ims.md` 6.2; kullanıcı olarak derler, `/opt` altına yazmaz); P-, I-, S-CSCF yapılandırması; `configs/kamailio/site.yaml`; `scripts/ims/gen_site.py`: `core.yaml` ve `site.yaml`'dan `/run/gstack-ims/`'i üretir, `--check` farkı yazar. P-CSCF, telefondan gelen ilk isteklere (SUBSCRIBE dahil) P-Asserted-Identity ekler: S-CSCF'nin `can_subscribe_to_reg`'i onsuz aboneliği reddeder. Denenmiş başlangıç yapılandırması: `.work/scratch/ims/k22-lab/smoke` Rx kuralları (`ims.md` 6.4): `Rx_AAR` yalnızca SDP'li yanıtta (`has_body("application/sdp")`) çağrılır, oturum yenileyen SDP'siz UPDATE'in yanıtında çağrılmaz; PCF her AAR'ı tam liste sayar ve eksik bileşenin kurallarını siler. `c=0.0.0.0` ile bekletmede (RFC 3264 §8.4) de `Rx_AAR` çağrılır, SDP değiştirilmez ve istek reddedilmez: PCF 2001 döner ve o bileşenin kurallarını olduğu gibi tutar. |
| Test, bağımsız referans | `ims.md` 6.7'deki deneylerin tümü `ims_client` (K22) ve sahte Rx/Cx ucuyla (K23) yinelenir. `ims_client` katı kipte koşar (`sip.tolerate` boş): 6.4'teki beş sapma yamalarla giderilmiştir. Her yama ayrıca sınanır: `build_kamailio.sh -x <no>` ile o yama ve üzerine kurulu olanlar olmadan derlenince kendi testi başarısız olur. Algoritma yaması için UE'nin sunduğu her sırada P-CSCF'nin seçtiği birleşim denetlenir. SIPp'in `register.xml` ve `caller.xml` senaryoları (K23), `ims.require_ipsec` kapalıyken Kamailio'ya karşı koşar; kayıt ve arama tamamlanır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `/opt/gstack` için H1'i bekler; `libmnl-dev` ve `sip-tester` geliştirmede kullanıcı dizinine açılır, gerçek kurulumları H1'dedir; commit veya yama uymuyorsa betik durur; birimler `systemd-analyze verify`'dan geçer; `gen_site.py` bozuk `site.yaml`'da çıktıyı siler ve 1 döner; günlükte `ck`, `ik` ve nonce yok |

#### J1 · `CudaL1` temeli: tanımlayıcı, çizge, konak yürütücüsü

| | |
|---|---|
| Amaç | GPU çekirdeklerinin faz biçimi, dört çizgenin tanımı ve onları GPU'suz koşturan `HostRuntime`. |
| Yazar | `src/phy/cuda/CMakeLists.txt`, `src/phy/cuda/descriptors.h`, `src/phy/cuda/graph_spec*`, `src/phy/cuda/runtime.h`, `src/phy/cuda/host_runtime.cpp`, `src/phy/cuda/kernels/common/`, `src/phy/cuda/kernels/fft.h`, `tests/phy/cuda/runtime/` |
| Bağımlı | A1, C1, T1 |
| Belge | `orin-nx.md` 4.2, 4.3, 4.4, 4.5, 4.7, 4.9, 4.12, 4.13, 7.1, 7.3 |
| Arayüz | `GpuRuntime`, `Mailbox`, `GSTACK_HD`, `UlDesc`, `UlResult`, `UlControl`, FFT çekirdeği. `GraphSpec`: `G_DL`, `G_UF` (PUSCH ön ucu), `G_UC` (UCI ve PRACH) ve `G_LD`'nin (hafif, ağır) dalga sayısına göre hazır 8 türü; her düğüm okuduğu ve yazdığı belleği bildirir. `HostRuntime` kipleri: `ordered`, `shuffled`, `parallel` (`GSTACK_HOST_GPU`); LDPC yinelemesini sanal başlangıç anında yürütür |
| Test, bağımsız referans | Sahte çekirdeklerle: kenar silinince `GraphSpec` hata verir; `shuffled` iki tohumla aynı sonucu verir; eklenen gecikme ve iptal. Bilerek bozulmuş örnekler (atomiksiz XOR, eksik kenar) `parallel` + `tsan`'da yakalanır, düzgün eşleri uyarı vermez. FFT, T1 vektörleriyle. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. `GSTACK_ENABLE_CUDA=HOST` CUDA kurulmadan derlenir; CUDA başlığı yalnızca `cuda_runtime.cu`'ya izinlidir; `GraphSpec`, 4.3 ve 4.4'teki düğüm ve kenarlarla birebirdir |

### Dalga 4: kodlama, alıcı parçaları, NF'ler

#### P5 · LDPC kodlayıcı, bölütleme, rate matching

| | |
|---|---|
| Amaç | PDSCH'in kodlama yolu; PUSCH'un ters rate matching'i ve HARQ toplaması. |
| Yazar | `src/phy/ldpc/encoder*`, `src/phy/ldpc/segmentation*`, `src/phy/ldpc/rate_match*`, `tests/phy/ldpc_encoder/`, `tests/phy/rate_match/` |
| Bağımlı | P2, T1 |
| Belge | `phy.md` 2.3, 4.1 |
| Arayüz | `segment()`, `encode()`, `rate_match()`, `rate_dematch()` (LBRM, RV, serpiştirme, doymalı toplama) |
| Test, bağımsız referans | T1 vektörleri; Sionna LDPC üreteç matrisleri ve `tb_refs`. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Tüm Z_c ve iki BG'de bit eşitliği; dört RV için rate match → dematch kimliği T1 vektörleriyle |

#### P6 · LDPC çözücü

| | |
|---|---|
| Amaç | Katmanlı ofset min-sum çözücü (skaler, AVX2) ve onu işçi havuzunda koşturan arka uç. |
| Yazar | `src/phy/ldpc/cpu/`, `tests/phy/ldpc_decoder/` |
| Bağımlı | P2, C5, T1, T3, T4 |
| Belge | `phy.md` 4.1, 5.3, 5.4, 8.2; `platform.md` 5, 5.1 |
| Arayüz | `LdpcDecoder`'ın CPU gerçeklemesi (`ldpc_backend: avx2`): açılışta ölçülen maliyet modeli, `fits` (ortak planın CPU ölçütü), sürerken yükselen `iteration_limit`, süre sınırı, iptal, CRC ile erken durdurma, ölçülen hız oranı |
| Test, bağımsız referans | Bağımsız referans: T3'ün BP çözücüsü; Sionna kod sözcükleri + AWGN. Kayıp, `ldpc_bler.vec`'in altı kodunun her birinde ayrı ölçülür: bizim 8 yineleme ↔ BP 8 yineleme (`phy.md` 8.2, "LDPC kaybı"). LLR ölçeği sabit 4'tür (`phy/common/llr.h`); β orana ve modülasyona göre seçilmez (`LdpcJob`'da Q_m yok): satır 0–3'te 2; öbür satırlarda ilk 2 yinelemede 2, sonra 1; zayıf LLR'si çok olan CB'de (`phy.md` 4.1) ilk 4 yinelemede 1, sonra 0. Kontrol mesajı 31'de (7,75 LLR) sınırlanır. Ortak plan, testin verdiği çevrim tablosuyla (`phy.md` 5.4, "Dört E işçisi birden yavaşlarsa"): iki slotta 4. iletimde 8 satırın sınır çiftleri, 75 µs plan payıyla ve takvimde d = 150, u + 1'in hazır anında d = 0 ile yeniden üretilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 4.1 sözleşmesinin 8 kuralı testli. CRC tutsa da bilgi bitlerinden birinin LLR'si 0 ise CB bitmiş sayılmaz: RV 1 ya da RV 2 ile yalnız parite alınmış CB `Ok` olmaz. Kural 5 (`phy.md` 5.4): sınırıyla yetişmeyen CB 4 yinelemeyle yetişiyorsa başlar, yetişmiyorsa `NotDecoded` olur; süren CB, r_i'li model ile kendi en kısa yinelemesinin (ilki hariç) büyüğüne göre bırakılır. r_i'de ilk yineleme sayılmaz, tek yinelemede biten CB r_i'yi yükseltmez, iki yinelemede biten kısasıyla yükseltir: 1,20 kat yavaş çekirdek **yapay sürelerle** ± %2 içinde okunur. `iteration_limit` sürerken yükselince CB yeni sınıra kadar sürer, yayımlanmış `PoolTask` değişmez. `cbs_left` `complete_one`'dan önce eksilir: işi hemen yeniden kullanan testte TSan uyarısı ve bozuk sayaç 0; BLER = 10⁻²'de aynı yinelemeli BP'ye kayıp altı kodun her birinde ≤ 0,3 dB; `a3_12` istisnası gerekmedi (`phy.md` 8.2); T4 ile ölçülen CB çevrimi `phy.md` 5.3 tablosunu aşmaz; skaler ve AVX2 bit bit aynı |

#### P7 · Polar ve kısa blok kod

| | |
|---|---|
| Amaç | Polar kodlayıcı, SCL çözücü, rate matching, kısa blok. |
| Yazar | `src/phy/polar/encoder*`, `src/phy/polar/rate_match*`, `src/phy/polar/polar_scl*`, `src/phy/polar/short_block*`, `tests/phy/polar/`, `tests/bench/polar/` |
| Bağımlı | P2, T1, T3 |
| Belge | `phy.md` 2.1, 2.2, 3.4, 4.2 |
| Arayüz | Kodlayıcı (I_IL, n_PC), CRC yardımlı SCL (L = 8), (32, K) blok kodu |
| Test, bağımsız referans | T1 ve Sionna Polar vektörleri; çözücü T3'ün SC çözücüsüyle. Kazanç, SC eğrileri `tests/vectors/decoders/polar_bler.vec`'te duran altı UCI kodunda ölçülür (K = 18, 25, 33, 51, 111, 311; E = 64–1000; AWGN, QPSK). Kod başına ön ölçüm ve sınır `phy.md` 8.2'de, "SCL kazancı"ndadır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Tüm K ve E uçlarında kodlayıcı bit eşit; SCL (L = 8) altı kodun her birinde `phy.md` 8.2'deki sınırı tutar: BLER = 10⁻²'de SC'ye kazancı, kayan noktalı SCL L = 8 ön ölçümünün en çok 0,2 dB altındadır; L = 2'ye düşürülmüş çözücü bu testten kalır |

#### P8 · Kanal kestirimi ve eşitleme

| | |
|---|---|
| Amaç | PUSCH için LS kestirim, süzme, CFO/TA, MRC/MMSE. |
| Yazar | `src/phy/uplink/channel_est*`, `src/phy/uplink/equalizer*`, `tests/phy/channel_estimator/` |
| Bağımlı | P1, T3, F2 |
| Belge | `phy.md` 3.3, 3.4, 3.6 |
| Arayüz | Kestirim, gürültü varyansı, zaman ofseti, CFO, eşitlenmiş semboller ve σ² |
| Test, bağımsız referans | T3 vericisi + bilinen kanal; kestirim hatası kuramsal LS sınırıyla karşılaştırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. n_rx = 1 ve 2; `phy.md` 3.6'daki TA ve CFO belirsizlik sınırlarında hata sınırı içinde |

#### P9 · PRACH algılayıcı

| | |
|---|---|
| Amaç | Format A2 ve B4 algılama. |
| Yazar | `src/phy/uplink/prach*`, `tests/phy/prach/` |
| Bağımlı | P1, P4, T3 |
| Belge | `phy.md` 3.2, 8.4 |
| Arayüz | `PrachDetector`: öndizi, T_A, SNR |
| Test, bağımsız referans | T3'ün A2 ve B4 örnekleri + AWGN; tam başarım taraması P16'dadır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. AWGN'de T_A hatası ≤ 0,26 µs; gürültüde yanlış alarm ≤ %0,1 |

#### R8 · HARQ, kaynak ızgarası, PDCCH ve PUCCH ayırma

| | |
|---|---|
| Amaç | Zamanlayıcının politikadan bağımsız çekirdeği. |
| Yazar | `src/ran/mac/harq/`, `src/ran/mac/sched/grid/`, `src/ran/mac/sched/pdcch/`, `src/ran/mac/sched/pucch/`, `tests/ran/harq/`, `tests/ran/grid/` |
| Bağımlı | R1, R2 |
| Belge | `ran-protocols.md` 2.2, 2.3, 2.4, 2.13; `phy.md` 6.3 |
| Arayüz | `HarqEntity` (DetState tablosu, `HarqRelease`), 40 slotluk ızgara, CCE ve PUCCH kaynak seçimi, `pusch_due` |
| Test, bağımsız referans | Testte ayrı yazılmış çakışma denetçisi: RE düzeyinde yeniden kurar ve kesişim arar. SSB slotunda (çift SFN, slot 0), VRB→PRB eşlemesinden sonra SSB'nin kısmen bile değdiği RB'yi alan PDSCH 0; k_SSB = 0 ve > 0, serpiştirmeli ve serpiştirmesiz (`ran-protocols.md` 2.4). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 32 UE, 20 ve 40 MHz, 10⁶ slotta çakışma 0; 2.3 durum tablosunun her satırı testli; dolu DL süreci ≤ 12 |

#### R9 · RRC UE durum makinesi

| | |
|---|---|
| Amaç | Bağlantı kurma, güvenlik, yetenek, yeniden yapılandırma, bırakma, yeniden kurma. |
| Yazar | `src/ran/rrc/ue/`, `tests/ran/rrc_ue/` |
| Bağımlı | R6, R4 |
| Belge | `ran-protocols.md` 2.6, 2.12, 6.2, 6.3, 6.4, 6.5, 6.6, 6.7, 10.2 |
| Arayüz | `IRrc`, CellGroupConfig ve RadioBearerConfig üretici, SRB PDCP kullanımı |
| Test, bağımsız referans | Durum × mesaj taraması; üretilen mesajlar pycrate ile çözülüp alan alan karşılaştırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Tanımsız geçiş 0; 6.3'teki 23 adım sahte NGAP ve MAC ile baştan sona koşar; bağlantı kopması her durumda bayraktır: 1 s'lik koruma süresi durur (toplam ≤ 10 s), yeni istek kuyruğa girer, `RadioLinkRecovered` ile yordam kaldığı yerden sürer (6.6); ürettiği her `UeL2Config`, `tests/ran/dci_rrc` denetçisinden geçer |

#### R10 · NGAP yordamları

| | |
|---|---|
| Amaç | gNB'nin N2 yordamları ve UE bağlamı eşlemesi. |
| Yazar | `src/ran/ngap/proc/`, `tests/ran/ngap_proc/` |
| Bağımlı | R7, C8 |
| Belge | `ran-protocols.md` 7.1, 7.2, 8.3 |
| Arayüz | `INgap` |
| Test, bağımsız referans | SCTP üzerinden, testte yazılmış basit bir AMF; kopma ve yeniden bağlanma aralıkları; ikinci `on_connected()` kopma sayılır; 2'den az akışta ve `send()` `false` dönünce ilişki kapanır; bilinmeyen yordamda zarfın kritikliğine göre Error Indication veya yok sayma (`read_ngap_envelope()`); NG SETUP REQUEST'e 10 s içinde yanıt gelmezse ilişki kapanır ve yeniden bağlanılır. `on_message()` içinde `close()` çağrılabilir; uç yalnız `on_closed()`'da veya `on_readable()` döndükten sonra yıkılır ya da yeniden kurulur, testi yazılır. Bağımsız AMF'ler I2'dedir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 7.2'deki her yordamın başarı ve başarısızlık yolu testli |

#### R16 · `ran-up` döngüsü

| | |
|---|---|
| Amaç | DRB PDCP, SDAP ve N3 ucunu tek thread'de süren iş işlevi. |
| Yazar | `src/ran/up/`, `tests/ran/up/` |
| Bağımlı | R4, R5 |
| Belge | `ran-protocols.md` 4.2, 4.5, 7.3, 9.2, 9.3, 9.5, 10.2, 10.3, 11 |
| Arayüz | `up_cmd` ve `up_evt`, taşıyıcı kaydı, `epoch` kabul kuralı, engel, `pump` ve RLC doluluk hedefi, bütünlüklü hız sınırı |
| Test, bağımsız referans | Sahte SLOT ve CP; kabul kuralı ve komut sırası 9.5'in tablolarından testte ayrı yazılmış bir denetçiyle sınanır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `ran-up` F50: soket ve `epoll` dışında `rt_guard` ihlali 0 · bağımsız denetim kapandı. 9.5'in UP adımları testli; komutu görülmemiş yeni `epoch`'lu mesaj hiçbir sırada oluşmaz; halka bekleme süresi ölçüldü |

#### K6 · AUSF ve UDM kimlik doğrulama

| | |
|---|---|
| Amaç | 5G-AKA, ARPF, SIDF ve abonelik verisi servisi. |
| Yazar | `src/core/ausf/`, `src/core/udm/arpf/`, `src/core/udm/sidf/`, `src/core/udm/service/`, `tests/core/aka/` |
| Bağımlı | K1, K4 |
| Belge | `core-network.md` 2.4, 3.1, 3.3, 3.5, 4.4, 8.2 |
| Arayüz | `Ausf`; `Udm`'un tamamı: `get_auth_vector`, `am_data`, `sm_data` |
| Test, bağımsız referans | USIM tarafı testte ayrı yazılır (MAC-A, SQN aralığı, AUTS); K_gNB zinciri UERANSIM ile I1'de. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. SQN kalıcı yazılmadan vektör dönmez; AUTS'un üç durumu testli |

#### K7 · UDM'nin HSS işlevi

| | |
|---|---|
| Amaç | IMS kimlikleri, IMS vektörü, servis profili, S-CSCF adı. |
| Yazar | `src/core/udm/hss/`, `tests/core/hss/` |
| Bağımlı | K1, K4, K6 |
| Belge | `core-network.md` 3.3, 4.4, 7.4, 8.2; `ims.md` 2.1, 2.4 |
| Arayüz | `ImsSubscriberData`, `ImsStateSink` (HSS) |
| Test, bağımsız referans | TS 35.208 setleri; `usim` ve `isim` sayaçları; ayırma biti. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 5G ve IMS vektörleri iç içe istendiğinde USIM modeli hiçbirini reddetmez |

#### K8 · SMF

| | |
|---|---|
| Amaç | PDU oturumu kurma, bırakma, kullanıcı düzlemini açma/kapatma, IP havuzu. |
| Yazar | `src/core/smf/session/`, `src/core/smf/ip_pool/`, `tests/core/smf_session/` |
| Bağımlı | K2, C2 |
| Belge | `core-network.md` 1.3, 2.3, 2.6, 6.4, 6.5 |
| Arayüz | `Smf` |
| Test, bağımsız referans | Sahte AMF, UPF, PCF, UDM; 5GSM durum × olay taraması; PCO alanları TS 24.008 örneklerinden. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `core-network.md` 2.6 yanıt tablosunun her satırı testli; tanımsız geçiş 0 |

#### K9 · AMF: kayıt ve güvenlik

| | |
|---|---|
| Amaç | 5GMM durum makinesinin kayıt, kimlik, kimlik doğrulama ve SMC yordamları. |
| Yazar | `src/core/amf/gmm/`, `tests/core/amf_gmm/` |
| Bağımlı | K2, K1, C2 |
| Belge | `core-network.md` 1.3, 2.3, 2.4, 2.5, 2.7 |
| Arayüz | Kayıt (initial, mobility, periodic), Identity, AKA, SMC, GUTI ayırma, UE bağlamı |
| Test, bağımsız referans | Sahte AUSF, UDM ve gNB; sahte saatle her zamanlayıcının 5. dolması. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 2.5 ret kuralları testli: SMC'den önce yalnızca izinli mesajlar gider; bu yordamlarda tanımsız geçiş 0 |

#### K12 · UPF: ses kuralları ve UE'ler arası anahtarlama

| | |
|---|---|
| Amaç | SDF süzgeçli PDR, MFBR, `ims` tamponu, aynı DNN'de iç anahtarlama. |
| Yazar | `src/core/upf/switching/`, `tests/core/upf_voice/`; `src/core/upf/{forwarder,packet,stats}` (süzgeç K3'ün `rules` dosyalarındadır) |
| Bağımlı | K3 |
| Belge | `core-network.md` 1.3, 6.4, 6.8; `ims.md` 1.3, 3.5 |
| Arayüz | `UserPlane::modify` ile ses kuralı; UE ↔ UE yolu |
| Test, bağımsız referans | İki sahte UE arasında RTP; paketin `gstun1`'de görünmediği `AF_PACKET` ile denetlenir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `core-upf` F10: soket, TUN ve `epoll` dışında `rt_guard` ihlali 0 · bağımsız denetim kapandı. Ses kuralı yokken UE'den UE'ye paket geçmez; gecikme ölçüldü ve kaydedildi |

#### V1 · RLC UM

| | |
|---|---|
| Amaç | 5QI 1 ve 5QI 2 taşıyıcılarının RLC UM varlığı. |
| Yazar | `src/ran/rlc/um*`, `tests/ran/rlc_um/` |
| Bağımlı | R3 |
| Belge | `ran-protocols.md` 3.1, 3.4, 3.5, 6.8.2 |
| Arayüz | `IRlcEntity` (um): 6 ve 12 bit SN |
| Test, bağımsız referans | Kayıp, sıra bozulması, `t-Reassembly`; durum değişkenleri R3'ün TS 38.322 denetçisiyle. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Tam SDU'da SN yok; pencere sınırları iki SN boyunda testli; bulandırma 60 s |

#### S1 · Test UE'si: NAS

| | |
|---|---|
| Amaç | UE tarafı 5GMM ve 5GSM; hem test UE'sinde hem sahte gNB'nin (S6) arkasında çalışır. |
| Yazar | `src/sim/CMakeLists.txt`, `src/sim/nas/`, `tests/e2e/test_ue/nas/` |
| Bağımlı | K1, K2, C2 |
| Belge | `core-network.md` 1.3, 2, 9.2; `ims.md` 2.2, 10.1 |
| Arayüz | UE NAS varlığı: kayıt, AKA (USIM modeli), servis isteği, iki oturum, MODIFICATION COMMAND, PCO |
| Test, bağımsız referans | NAS codec'i ortaktır (K2'de dış örneklerle sınanır); yordamlar TS 24.501'in UE maddelerinden, AMF/SMF kodu okunmadan yazılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. K8 ve K9 yazarlarından farklı bir geliştirici yazdı; sahte AMF ile tüm yordamlar koşar |

### Dalga 5: kanallar, yordamlar, test UE'si

#### P10 · SSB ve PDCCH

| | |
|---|---|
| Amaç | DL'nin denetim kanalları. |
| Yazar | `src/phy/downlink/ssb*`, `src/phy/downlink/pdcch*`, `tests/phy/ssb/`, `tests/phy/pdcch/` |
| Bağımlı | P1, P3, P7, T2 |
| Belge | `phy.md` 2, 2.1, 2.2 |
| Arayüz | Izgaraya yazan `SsbEncoder`, `PdcchEncoder` |
| Test, bağımsız referans | T2 vektörleri; OAI nrUE ile hücre arama ve MIB/SIB1 çözme I3'tedir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. SFN'nin 10 biti ve yarım çerçeve biti 1024 çerçevede doğru; T2 farkı < 1e-5 |

#### P11 · PDSCH ve CSI-RS

| | |
|---|---|
| Amaç | DL veri kanalı, TRS ve CQI kaynağı. |
| Yazar | `src/phy/downlink/pdsch*`, `src/phy/downlink/csi_rs*`, `tests/phy/pdsch/`, `tests/phy/csi_rs/` |
| Bağımlı | P1, P3, P5, T2 |
| Belge | `phy.md` 2, 2.3, 2.4 |
| Arayüz | `PdschEncoder`, `CsiRsGenerator` |
| Test, bağımsız referans | T2 vektörleri; Sionna `tb_refs`; NR-FR1-TM içerikleri. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. VRB→PRB'nin üç durumu, SSB ve rezerve RE çıkarma, `InvalidPdu` koşulları testli; SSB indeksi 0'a değen tip A PDSCH, `rate_match_ssb`'den bağımsız reddedilir |

#### P12 · PUSCH alıcısı

| | |
|---|---|
| Amaç | Demodülasyondan TB CRC'sine kadar PUSCH; UCI ayrıştırma, DTX, HARQ tamponu. |
| Yazar | `src/phy/uplink/pusch*`, `src/phy/uplink/harq_buffer*`, `tests/phy/pusch/` |
| Bağımlı | P3, P5, P6, P7, P8, T3 |
| Belge | `phy.md` 3.3, 6.1, 6.3 |
| Arayüz | `PuschReceiver` (ön uç ve CB işleri ayrı), `HarqBuffer`, `UciPart` üretimi |
| Test, bağımsız referans | T3 ve Sionna PUSCH vericileri; yer tutucular `tests/vectors/uplink/pusch_uci.vec` ile sınanır. Başarım taraması P16'dadır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Yer tutucu tablosunun her satırı ve DTX ölçütü testli; UCI, LDPC beklemeden çıkar; `out_bits`'i 8'in katı olmayan PUSCH `InvalidPdu` ile kapanır (`phy.md` 2.3), testli |

#### P13 · PUCCH alıcısı

| | |
|---|---|
| Amaç | Format 0, 1 ve 2. |
| Yazar | `src/phy/uplink/pucch*`, `tests/phy/pucch/` |
| Bağımlı | P1, P3, P7, P8, T3, T5 |
| Belge | `phy.md` 3.4, 6.3 |
| Arayüz | `PucchReceiver` (F0, F1, F2; `Detection.margin_db`) |
| Test, bağımsız referans | T3 örnekleri + AWGN. F1'i nrUE yeterince sınamaz; dış referansı `nr_pucchsim`'dir (T5): aynı SNR'lerde hata oranları karşılaştırılır. Tarama P16'dadır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. F0'ın bütün m_cs hipotezleri testli; gürültüde DTX→ACK ≤ %1; A ≥ 12'de DMRS yanlış alarmı (hedef %5) ve DTX→ACK (beklenen yaklaşık %0,3) benzetimle doğrulanır (`phy.md` 3.4, madde 7) |

#### R11 · Zamanlayıcı politikası ve bağlantı uyarlaması

| | |
|---|---|
| Amaç | DL/UL sıralama, izin boyu, OLLA, güç, TA, BSR/PHR. |
| Yazar | `src/ran/mac/sched/policy/`, `src/ran/mac/sched/link/`, `tests/ran/sched/` |
| Bağımlı | R8 |
| Belge | `ran-protocols.md` 2.4, 2.8, 2.9, 2.10, 2.12; `orin-nx.md` 6.2 |
| Arayüz | `ISchedulerPolicy`, slot başına DL ve UL çizelgeleme |
| Test, bağımsız referans | Kapalı çevrim kanal modeli; OLLA dengesinde BLER ölçülür. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. OLLA %10 ± %2'de dengelenir (hedef); UL slotunda ΣC ≤ 14; Orin NX için yapılandırmadan daha küçük sınır verilebilir (`ul_max_cb_per_slot`) ve o da aşılmaz |

#### R12 · Rastgele erişim, SI ve paging çizelgeleme

| | |
|---|---|
| Amaç | Msg1–Msg4, SIB1, SI ve paging anları. |
| Yazar | `src/ran/mac/ra/`, `src/ran/mac/sched/broadcast/`, `tests/ran/ra/`, `tests/ran/broadcast/` |
| Bağımlı | R8 |
| Belge | `ran-protocols.md` 2.5, 2.6, 2.10, 2.12, 9.5 |
| Arayüz | RA durum makinesi, `PrachPdu`, SIB1/paging yerleşimi, 40 ms'de bir çekişmeli PDCCH emri (hücrede Msg3 beklenirken yazılmaz) |
| Test, bağımsız referans | Zaman çizelgesi 2.6 ve TS 38.213 8.2–8.4 sınırlarıyla testte ayrı hesaplanır. SIB1, SI, RAR, çağrı ve Msg4, SSB slotuna denk gelince SSB'nin değdiği RB'leri almaz (`ran-protocols.md` 2.4). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Çekişme, Msg3 yeniden iletimi, C-RNTI CE ve kaynak yenileme yolları testli; kopmuş UE'nin Msg3'ü nedene göre yanıtlanır veya yanıtsız kalır, `RlcMaxRetx` ve `StopCell`'de ilk Msg3'ten sonra 1,2 s o C-RNTI'ye PDCCH 0; RA sürerken yazılan emir 0 |

#### K10 · SMF: GBR akış ve ağdan değiştirme

| | |
|---|---|
| Amaç | PCC kuralını QoS akışına bağlama; akış ekleme, değiştirme, silme. |
| Yazar | `src/core/smf/qos_flow/`, `tests/core/smf_qos/` |
| Bağımlı | K8, K5 |
| Belge | `core-network.md` 1.3, 2.6, 6.8, 7.4; `ims.md` 2.6, 3.2, 3.3 |
| Arayüz | `SmPolicySink`, `ImsStateSink` (SMF), T3591 yordamı, P-CSCF kurtarması, oturum bitince `ImsDeregistration` |
| Test, bağımsız referans | Sahte gNB ve UE ile kur, değiştir, sil; ret ve Notify; değişiklik sırasında SERVICE REQUEST. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. UPF kural sırası testli: UL PDR istekten önce, DL PDR yanıttan sonra |

#### K19 · AMF: servis isteği, paging, kayıt silme

| | |
|---|---|
| Amaç | Bağlı ve boş durum arasındaki yordamlar. |
| Yazar | `src/core/amf/service/`, `tests/core/amf_service/` |
| Bağımlı | K9 |
| Belge | `core-network.md` 1.2, 1.3, 2.3, 2.7, 6.4, 7.4 |
| Arayüz | Servis isteği, paging, AN bırakma, kayıt silme (iki yön), yapılandırma güncelleme; `AmfN1N2` |
| Test, bağımsız referans | Sahte SMF ve gNB; T3513, T3522, T3555 yolları; 7.4'ün AMF satırları. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Durum × olay taramasında tanımsız geçiş 0; yanıtsız paging SMF'ye `n1n2_failed` verir |

#### K11 · AMF: ses yeteneği ve VoPS

| | |
|---|---|
| Amaç | UE Radio Capability Check sırası ve IMS VoPS biti. |
| Yazar | `src/core/amf/voice/`, `tests/core/amf_voice/` |
| Bağımlı | K9 |
| Belge | `core-network.md` 1.3, 2.5; `ims.md` 2.2 |
| Arayüz | `ImsStateSink` (AMF), ses göstergesi saklama |
| Test, bağımsız referans | Sahte gNB ile ilk, mobility ve periodic kayıt; yanıtsız denetim. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 2.5'teki dört koşulun 16 bileşimi testli |

#### K13 · AMF'nin N2 sunucusu

| | |
|---|---|
| Amaç | SCTP sunucusu, NGAP mesajları ↔ 5GMM/SMF. |
| Yazar | `src/core/amf/ngap/`, `tests/core/amf_ngap/` |
| Bağımlı | K9, C7, C8 |
| Belge | `core-network.md` 1.2, 7.2, 7.4; `ran-protocols.md` 7.1, 8.3 |
| Arayüz | NGAP dağıtıcısı, UE NGAP bağlamı, paging |
| Test, bağımsız referans | pycrate ile kurulmuş gNB mesajları; R7/R10 kodu kullanılmaz. İkinci `on_connected()`: UE'ler CM-IDLE olur, NG SETUP beklenir; 2'den az akışta ve `send()` `false` dönünce ilişki kapanır. `on_message()` içinde `close()` çağrılabilir; uç yalnız `on_closed()`'da veya `on_readable()` döndükten sonra yıkılır ya da yeniden kurulur, testi yazılır. Bağımsız gNB'ler I1'dedir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 1.2'deki yordamların NGAP yanı testli; çözülemeyen mesaj ilişkiyi kapatmaz |

#### K15 · Diameter: Cx ve Rx sunucusu

| | |
|---|---|
| Amaç | Kamailio'ya açılan Diameter ucu: `codec` ve `server` katmanları; iş kuralı içermez. |
| Yazar | `src/core/dia/`, `tests/core/dia/`, `tests/fuzz/dia/` |
| Bağımlı | K5, K7, K16, C2 |
| Belge | `ims.md` 2.6, 6.4, 6.5, 9; `core-network.md` 7.4, 8.2 |
| Arayüz | CER/CEA, DWR, DPR; Cx (UAR, MAR, SAR, LIR, RTR) ve Rx (AAR, STR, ASR) ↔ `ImsSubscriberData`, `PolicyAuthorization`, `AfEventSink`, `ImsDeregistration`, `ImsStateSink` |
| Test, bağımsız referans | Bağımsız referans: Kamailio (K16) ile CER/CEA, DWR ve bütün komutlar; AVP düzeni TS 29.229 ve 29.214 tablolarından. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Bulandırma 60 s, çökme 0; bozuk uzunlukta bağ kapanır, süreç durmaz; üç eşin kopma ve dönme sıraları testli |

#### S2 · Test UE'si: hücre arama, PBCH, PDCCH

| | |
|---|---|
| Amaç | Örnekten MIB'e ve DCI'ya giden alıcı. |
| Yazar | `src/sim/phy_rx/sync/`, `src/sim/phy_rx/pbch/`, `src/sim/phy_rx/pdcch/`, `tests/e2e/test_ue/phy_rx_ctrl/` |
| Bağımlı | P1, P3, P4, P7, T2, S1 |
| Belge | `phy.md` 1.3, 2.1, 2.2; `platform.md` 3.2 |
| Arayüz | `cs16` → eşzamanlama, MIB, kör DCI çözme |
| Test, bağımsız referans | Önce T2 vektörleriyle sınanır, sonra gNB vericisiyle. `src/phy/downlink` okunmadan TS 38.211–38.213'ten yazılır; ortak olan yalnızca dış vektörlü çekirdeklerdir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. P10 yazarından farklı bir geliştirici yazdı; T2'nin SSB ve PDCCH ızgaralarının tamamı çözülür |

#### S3 · Test UE'si: UL vericisi

| | |
|---|---|
| Amaç | PRACH, PUCCH, PUSCH (UCI bindirme), SRS; P16'nın sinyal kaynağı. |
| Yazar | `src/sim/phy_tx/`, `tests/e2e/test_ue/phy_tx/` |
| Bağımlı | P1, P3, P4, P5, P7, T3, T5, S1 |
| Belge | `phy.md` 3.2, 3.3, 3.4 |
| Arayüz | UE L1 vericisi: MAC isteği → `cs16`; TA ve CFO uygular |
| Test, bağımsız referans | T3 vektörleriyle ve Sionna PUSCH çıktısıyla (T5); `src/phy/uplink` okunmadan yazılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. P8, P9, P12, P13 yazarlarından farklı bir geliştirici yazdı; T3 farkı < 1e-5. Bu geçmeden P16 başlamaz |

#### S4 · Test UE'si: MAC

| | |
|---|---|
| Amaç | UE tarafı MAC: RA, HARQ, BSR, SR, PHR, LCP. |
| Yazar | `src/sim/mac/`, `tests/e2e/test_ue/mac/` |
| Bağımlı | A3, C2, R3, S1 |
| Belge | `ran-protocols.md` 2.6, 2.7, 2.8, 2.10 |
| Arayüz | UE MAC; RLC varlıkları gNB ile ortaktır |
| Test, bağımsız referans | MAC PDU codec'i ve yordamlar TS 38.321'den ayrı yazılır; `src/ran/mac` okunmaz. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. R1, R8, R11–R13 yazarlarından farklı bir geliştirici yazdı; sahte gNB ile RA ve HARQ yolları koşar |

#### S6 · Sahte gNB: N2 ve N3

| | |
|---|---|
| Amaç | Radyosuz gNB: çekirdeği ve IMS'i test UE'sinin NAS'ı ile sürer. |
| Yazar | `src/sim/fake_gnb/`, `tests/e2e/fake_gnb/` |
| Bağımlı | C7, C8, S1 |
| Belge | `core-network.md` 1.2, 1.3, 9.2; `ims.md` 2.2, 10.1; `ran-protocols.md` 7.2, 7.3 |
| Arayüz | NG Setup, Initial UE, Context Setup, Session Setup/Modify/Release/Notify, Capability Check, Context Release (nedeni seçilir), paging yanıtı, GTP-U; istenen adımda ret veya sessizlik |
| Test, bağımsız referans | Mesajlar pycrate ile çözülüp denetlenir; `src/ran/ngap` ve `src/ran/gtpu` okunmaz ve kullanılmaz. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. R7, R10 ve K13 yazarlarından farklı bir geliştirici yazdı; 9.2'nin "Ses akışı" ve "Boştaki UE" maddelerindeki her olay üretilebilir |

#### V3 · RRC/NGAP: ses yordamları ve anahtar yenileme

| | |
|---|---|
| Amaç | Session Modify, Notify, Capability Check, GBR kabul denetimi, DRB kimliği, hücre içi handover ile anahtar yenileme. |
| Yazar | `src/ran/rrc/ue/voice*`, `src/ran/rrc/ue/rekey*`, `src/ran/ngap/proc/voice*`, `tests/ran/rrc_voice/`, `tests/ran/rekey/` |
| Bağımlı | R9, R10 |
| Belge | `ran-protocols.md` 2.4.1, 6.8, 7.2, 9.5 |
| Arayüz | Akış ekleme/değiştirme/silme, `t304` dolması, eski anahtar kümesi |
| Test, bağımsız referans | Mesajlar pycrate ile çözülür; K_gNB* TS 33.501 A.11'den testte ayrı hesaplanır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 100 ardışık çağrıda (kimlik, COUNT) yinelenmez |

#### P18 · L1 arka uçlarının ortak testleri

| | |
|---|---|
| Amaç | `CpuL1` ve `CudaL1`'i, ayrıca LDPC çözücü yollarını aynı vektör ve ölçütle sınayan tek test programı. |
| Yazar | `tests/phy/backend/`, `tests/vectors/l1/` |
| Bağımlı | A1, P6, T2, T3 |
| Belge | `phy.md` 4.1, 6.1, 6.4, 6.5, 8.2 |
| Arayüz | `test_ldpc_backend` (skaler, AVX2, NEON), `test_l1_backend` (`cpu`, `cuda`) |
| Test, bağımsız referans | Girdi ve beklenen çıktı T1–T3 vektörleridir; hiçbir arka uçtan üretilmez. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `phy.md` 8.2'deki sekiz satır kodlandı; P6'nın çözücüsü LDPC satırlarını geçer; bilerek bozulmuş bir sahte arka uç her satırda yakalanır. `L1` DL satırı P14'te, UL ve sözleşme satırları P15'te kapanır. P6, P14, P15 ve J paketlerinin yazarlarından farklı bir geliştirici yazdı |

#### J2 · GPU LDPC çekirdeği

| | |
|---|---|
| Amaç | `ldpc_dec` ve `tb_finish`: CB başına bir blok, yineleme döngüsü çekirdeğin içinde. |
| Yazar | `src/phy/cuda/kernels/ldpc_dec.h`, `src/phy/cuda/kernels/tb_finish.h`, `tests/phy/cuda/ldpc/` |
| Bağımlı | J1, P2, P6, T3 |
| Belge | `orin-nx.md` 4.6, 4.7, 4.8, 4.13, 7.3; `phy.md` 4.1 |
| Arayüz | `LdpcDec`: 4 şeritli paketli gövde, hafif (≤ 27 satır) ve ağır dalga türü; Z_c 4'ün katı değilse tek şeritli gövde (O-5 karşılaştırması için her Z_c'de derlenir). `TbFinish`. Yineleme sınırı ve iptal biti `UlControl` sözcüğünden gelir; her yinelemenin başında bir kez okunur, sınır iş sürerken yükselebilir |
| Test, bağımsız referans | P6'nın skaler yolu ve T3'ün BP referansı; iki BG, tüm Z_c, 4–46 satırlık etkin satır kümeleri, CRC ile durma; `HostRuntime`'ın üç kipinde. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Aynı LLR'den skaler yolla aynı bitler ve aynı yineleme sayısı; sınır 4 … 8 iken çekirdek tam o yinelemede durur, sürerken yükseltilen sınıra kadar sürer; iptalde CB `cb_not_run` olur; `sizeof(Shared)` 4.6 sınırında (`static_assert`) |

#### J8 · aarch64 çekirdekleri

| | |
|---|---|
| Amaç | GPU'suz 20 MHz yedek yolu ve CPU'da kalan işler. |
| Yazar | `src/phy/crc/crc_armce.cpp`, `src/phy/ldpc/cpu/ldpc_dec_neon.cpp`, `src/phy/ldpc/rate_match_neon.cpp`, `src/phy/modulation/demapper_neon.cpp`, `src/phy/ofdm/ofdm_neon.cpp`, `src/radio/uhd/sc12_neon.cpp` |
| Bağımlı | P2, P3, P4, P5, P6, F3 |
| Belge | `orin-nx.md` 5, 7.2; `phy.md` 7 |
| Arayüz | Var olan çekirdek tablolarına `neon` ve `armce` girişi |
| Test, bağımsız referans | Skaler eşin testleri, aynı vektörlerle, `qemu-aarch64-static` altında. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Tam sayılı çekirdekler bit bit aynı; kayan noktalılar testte yazılı sınırda. Süre ölçülmez (H10) |

### Dalga 6: birleşen katmanlar

#### S8 · Test UE'si: PDSCH ve CSI

| | |
|---|---|
| Amaç | DL veri kanalının çözülmesi ve CQI ölçümü. |
| Yazar | `src/sim/phy_rx/pdsch/`, `src/sim/phy_rx/csi/`, `tests/e2e/test_ue/phy_rx_data/` |
| Bağımlı | S2, P5, P6, T2 |
| Belge | `phy.md` 2.3, 2.4 |
| Arayüz | DCI → TB, HARQ birleştirme, CQI |
| Test, bağımsız referans | T2 vektörleriyle; `src/phy/downlink` okunmaz. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. P11 yazarından farklı bir geliştirici yazdı; T2'nin PDSCH ızgaralarının tamamı çözülür |

#### S9 · Test UE'si: RRC

| | |
|---|---|
| Amaç | UE tarafı RRC: kurma, güvenlik, yetenek, yeniden yapılandırma, yeniden kurma, paging. |
| Yazar | `src/sim/rrc/`, `tests/e2e/test_ue/rrc/` |
| Bağımlı | C7, R4, S1, S4 |
| Belge | `ran-protocols.md` 6.2, 6.3, 6.4, 6.5 |
| Arayüz | UE RRC; PDCP varlıkları gNB ile ortaktır |
| Test, bağımsız referans | RRC mesajları pycrate ile doğrulanır; `src/ran/rrc` okunmaz. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. R6 ve R9 yazarlarından farklı bir geliştirici yazdı; sahte gNB ile 6.3'ün UE adımları koşar |

#### P14 · `CpuL1`: DL ve kontrol

| | |
|---|---|
| Amaç | `CpuL1` sınıfı ve `l1-dl`: Config/Start/Stop zinciri, DL iş grafiği, geç mesajda kendi başına yayın. |
| Yazar | `src/phy/l1_factory.cpp`, `src/phy/processor/cpu_l1*`, `src/phy/processor/dl*`, `src/phy/processor/control*`, `tests/phy/processor_dl/` |
| Bağımlı | P4, P10, P11, P18 |
| Belge | `phy.md` 5.1, 6.1, 6.2, 6.4, 6.5; `platform.md` 2.6 |
| Arayüz | `make_l1`, `L1` arayüzünün `CpuL1` gerçeklemesi (`l1_backend: cpu`), `dl_budget_us()` |
| Test, bağımsız referans | Sahte L2 ile geç, eksik ve bozuk mesaj; çıkan ızgara T2 ile. Başvuru sayaçları test sonunda sıfırdır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. P18'in `L1` DL satırı geçer; son mesajdan `tx_slot`'a süre ölçüldü, `dl_budget_us()` ile karşılaştırıldı |

#### P16 · L1 uygunluk benzetimi

| | |
|---|---|
| Amaç | TS 38.104 Bölüm 8 başarım taramaları. |
| Yazar | `tests/phy/conformance/`, `tests/bench/results/conformance/` |
| Bağımlı | P9, P12, P13, S3, F2, T5 |
| Belge | `phy.md` 8.2, 8.3, 8.4 |
| Arayüz | `gstack-l1-conformance`: PUSCH, PUCCH, PRACH ve verici EVM taraması |
| Test, bağımsız referans | Sinyal kaynağı T3 ve Sionna ile doğrulanmış S3'tür; sınırlar standardındır. PUCCH F1 eğrisi ayrıca `nr_pucchsim` ile karşılaştırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 8.4 tablolarının tamamı n_rx = 2 ile geçer, hedef pay ≥ 0,5 dB; n_rx = 1 tabanı kaydedildi. PHY yazarlarından farklı bir geliştirici yazdı |

#### R13 · MAC slot döngüsü

| | |
|---|---|
| Amaç | SLOT bağlamının birleştirilmesi: bildirimler, RLC, çizelgeleme, L1 istekleri; MAC `pcap`. |
| Yazar | `src/ran/mac/slot/`, `src/ran/mac/pcap/`, `tests/ran/mac_slot/` |
| Bağımlı | R3, R11, R12 |
| Belge | `ran-protocols.md` 2.1, 2.12, 9, 10.2, 10.3, 11, 13.1, 13.3; `phy.md` 6.1, 6.4 |
| Arayüz | `ran-slot` iş işlevi, `IPhyPort` kullanıcısı, Wireshark MAC-NR çerçevesi. UL PDU'sunun `Error`'ı `Crc`'den (PUCCH'te `Uci`'den) önce gelir (`phy.md` 6.1). `ran-slot`, tik sonunda tüketici başına en çok bir `notify()` yapar (`ran-protocols.md` 11). Çizelgeleme sırası (`ran-protocols.md` 2.1, adım 6): `begin_slot` → yayın → `hold_ul_places` → `RandomAccess::schedule_dl(…, held)` → `Scheduler::schedule_dl` → `schedule_msg3_repetition(…, held)` → `Scheduler::schedule_ul` → `build` |
| Test, bağımsız referans | 10⁶ slot: rastgele UE, HARQ hatası, SR/BSR, `LateRequest` ve `SlotMissed`; R8'in çakışma denetçisi. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 13.1'in zamanlayıcı, HARQ ve bağlantı kopması satırları geçer; `RadioLinkFailure` kopma başına bir kez, `RadioLinkRecovered` UE duyulunca yazılır; `Dtx`'ten sonra süren HARQ süreçleri, Msg3'ün bıraktığı UL süreç 0 ile hiç duyulmamış ve artık hiçbir izne sığmayan UL TB'si (bırakılır, NDI çevrilir) dışında, aynı NDI ile devam eder, `TimingAlignment`'tan sonra yalnız UL süreçleri yeni TB ve çevrilmiş NDI ile başlar, ACK almamış DL TB'leri aynı NDI ve RV 0 ile yinelenir (2.12), hepsi testli; `SlotMissed` alan slotun `Dtx`'i OLLA, AL ve bağlantı hatası sayacına yazılmaz; slot işi ≤ 100 µs ortalama, ≤ 300 µs en kötü (hedef) ölçüldü |

#### V2 · Zamanlayıcı: GBR ve DRX

| | |
|---|---|
| Amaç | QoS sınıfları, jeton kovaları, UL ses izni, GFBR bildirimi, C-DRX. |
| Yazar | `src/ran/mac/sched/qos/`, `src/ran/mac/sched/drx/`, `tests/ran/sched_qos/` |
| Bağımlı | R11 |
| Belge | `ran-protocols.md` 2.4.1, 2.11, 13.1 |
| Arayüz | Sınıf A–D sıralaması, GFBR/MFBR/AMBR, `is_active()` |
| Test, bağımsız referans | Doygun veri + N ses akışı; gecikme dağılımı testte ayrı hesaplanır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Ses paketlerinin ≥ %98'i AN PDB içinde; MFBR aşılmaz |

#### K14 · `gstack-core` uygulaması

| | |
|---|---|
| Amaç | Çekirdek süreci: yapılandırma, başlatma, kapatma, olay kuyruğu. |
| Yazar | `src/core/app/`, `configs/core/`, `tests/core/app/` |
| Bağımlı | C3, C4, K3, K5, K6, K7, K8, K10, K11, K12, K13, K19, S6 |
| Belge | `core-network.md` 7.1, 7.2, 7.3, 7.5, 8.2; `platform.md` 2.4 |
| Arayüz | `gstack-core`, `--print-net`; IMS'siz çalışır, `dia` K18'de bağlanır. `zero_openssl_memory()` (`security/openssl_memory.h`) açılışta, OpenSSL'den önce çağrılır; hata döndürürse süreç çıkar. `UpfConfig::max_sessions` = `max_ues` × DNN sayısı; `Upf::fd()` `epoll`'a eklenir, `on_readable()` hata dönerse süreç çıkar |
| Test, bağımsız referans | Sahte gNB (S6) ile kayıt, iki oturum, veri, idle, paging; açılışın her adımında hata. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `core-upf` F10: soket, TUN ve `epoll` dışında `rt_guard` ihlali 0 · bağımsız denetim kapandı. SIGTERM yolu ve 7.5'in her denetimi testli; veri oturumu `unshare -Urn` içinde iki yönde geçer |

#### J3 · GPU ön ucu: OFDM, PRACH, PUCCH

| | |
|---|---|
| Amaç | `G_UF`'nin ilk düğümü (`rx_ofdm`) ve `G_UC`'nin PUCCH, PRACH ve Polar SCL düğümleri. |
| Yazar | `src/phy/cuda/kernels/rx_ofdm.h`, `src/phy/cuda/kernels/prach*`, `src/phy/cuda/kernels/pucch*`, `src/phy/cuda/kernels/polar_scl.h`, `tests/phy/cuda/front_end/` |
| Bağımlı | J1, P4, P7, P9, P13 |
| Belge | `orin-nx.md` 3.2, 4.4, 4.9, 4.13, 7.3; `phy.md` 3.1, 3.2, 3.4 |
| Arayüz | Çekirdek gövdeleri; tablolar Config'te üretilir. `polar_scl` `G_UC`'nin son düğümüdür, PUCCH ve PUSCH'un ≥ 12 bitlik UCI'sini çözer |
| Test, bağımsız referans | T1 ve T3 vektörleri; `CpuL1`'in skaler eşi; `HostRuntime`'ın üç kipinde. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Göreli hata ≤ 10⁻⁵; Polar ve kısa blok kararları bit bit aynı |

#### J5 · GPU DL çekirdekleri

| | |
|---|---|
| Amaç | `G_DL`: ızgara sıfırlama, CRC, LDPC ve Polar kodlama, eşleme, IFFT. |
| Yazar | `src/phy/cuda/descriptors.h` (yalnız `DlDesc`), `src/phy/cuda/kernels/grid_clear.h`, `src/phy/cuda/kernels/ctrl_encode.h`, `src/phy/cuda/kernels/ctrl_map.h`, `src/phy/cuda/kernels/tb_crc_seg.h`, `src/phy/cuda/kernels/ldpc_encode.h`, `src/phy/cuda/kernels/rm_mod_map.h`, `src/phy/cuda/kernels/ofdm_mod.h`, `tests/phy/cuda/downlink/` |
| Bağımlı | J1, P10, P11 |
| Belge | `orin-nx.md` 4.3, 4.9, 4.13, 7.3; `phy.md` 2 |
| Arayüz | Çekirdek gövdeleri; `DlDesc` |
| Test, bağımsız referans | T1 ve T2 vektörleri; `CpuL1`'in skaler eşi; `HostRuntime`'ın üç kipinde. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Modülasyona kadar bit bit aynı; `cs16` farkı ≤ 1 |

#### J7 · CUDA çalışma zamanı ve GPU ölçüm aracı

| | |
|---|---|
| Amaç | `cuda_runtime.cu` ve aygıt geldiğinde, `CudaL1` bitmeden koşacak denemeler: başlatma gecikmesi ve LDPC süresi. |
| Yazar | `src/phy/cuda/cuda_runtime.cu`, `src/tools/gpu_probe/`, `scripts/dev/check_ptxas.py` |
| Bağımlı | J1, J2 |
| Belge | `orin-nx.md` 4.5, 4.6, 4.7, 4.12, 6.2, 6.4, 7.1, 7.3 |
| Arayüz | `GpuRuntime`'ın CUDA gerçeklemesi, LDPC çekirdeklerinin sarmalayıcıları; `gstack-gpu-probe`: O-1'in GPU kısmı, O-2, O-3, O-5. O-5, 46 satırlık CB'nin 8 yinelemesini (T8) paketli ve tek şeritli gövdeyle ölçer, 6.2'deki "Yetişmezse" tablosunun hangi satırına düştüğünü yazar |
| Test, bağımsız referans | `nvcc-check` preset'i: `sm_87` için derlenir; shared ve yazmaç sınırı `-Xptxas -v` çıktısından denetlenir, LDPC'nin komut sayısı raporlanır. Çalıştırma H10'dadır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: yalnızca 4.11'deki üç CUDA çağrısı izinli; aygıtta H10'da sınanır · bağımsız denetim kapandı. H1'i (`nvcc`) bekler; `nvcc` uyarısı 0, 4.6 kaynak sınırları tutar |

### Dalga 7: L1 UL, slot döngüsünün tamamı, ağ hazırlığı

#### S7 · Test UE'si: ses taşıyıcıları ve yenileme

| | |
|---|---|
| Amaç | UE tarafı RLC UM, SDAP, DRX ve `reconfigurationWithSync`; ROHC yeri V5 için açık bırakılır. |
| Yazar | `src/sim/voice/`, `tests/e2e/test_ue/voice/` |
| Bağımlı | S4, S9, V1 |
| Belge | `ran-protocols.md` 2.6, 2.11, 4.5, 4.6, 5, 6.8 |
| Arayüz | Ses DRB'si, iki oturum, DRX zamanlayıcıları, `masterKeyUpdate` ve `t304` |
| Test, bağımsız referans | SDAP ve DRX TS 37.324 ve TS 38.321'den ayrı yazılır; V2, V3 ve R5'in kodu okunmaz. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. V2 ve V3 yazarlarından farklı bir geliştirici yazdı; sahte gNB ile akış ekleme, silme ve anahtar yenileme koşar |

#### P15 · `CpuL1`: UL

| | |
|---|---|
| Amaç | `l1-rx` ve `l1-ul`: `ul_job`, HARQ kaydı yaşamı, iki UL slotunun ortak yineleme planı, işçi dağıtımı, süre sınırı. |
| Yazar | `src/phy/processor/ul*`, `tests/phy/processor_ul/` |
| Bağımlı | P14, P9, P12, P13, C5, P18 |
| Belge | `phy.md` 5.4, 6.1, 6.4, 6.5; `platform.md` 2.6 |
| Arayüz | `phy_ul` ve `rx_chunk` tüketicisi; `ind_ul`, `ind_rx` üreticisi |
| Test, bağımsız referans | 6.1'deki kayıt tablosu ve Stop zinciri durum taramasıyla; işler rastgele geciktirilir. Ortak plan (`phy.md` 5.4): sonraki slotun isteği elde, geç, hiç yok ve örnekleri kayıp durumları; geç istekte pay ayrılmaz, kayıpta ve öndeki slot erken bitince süren slotun sınırı yükselir; `phy.md` 5.4 taraması (hız biliniyor 10 240, yavaşlama yeni başladı 8192 durum) ön uç, plan, ters RM ve TB CRC sürelerini de içeren 1 µs adımlı benzetimle yinelenir. TB başına hazır anı: ilk TB dahil, kendi ters RM'sinden sonra. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. P18'in `L1` UL ve sözleşme satırları geçer (DL ile birlikte, tam `CpuL1`); Stop'tan sonra tutulan `BufferRef` 0; taramada `pusch_due` hiçbir durumda aşılmaz, hız bilinirken 4 yinelemeden az alan CB 0'dır; başlamadan kalan CB'li TB `deadline_hit = true` ile bildirilir ve sonraki iletimde yalnız eksik CB'ler çözülür; `pusch_due`'dan sonra gelen `Crc` atılmaz |

#### R17 · Slot döngüsünde QoS ve DRX

| | |
|---|---|
| Amaç | V2'nin sınıflandırıcısını ve DRX yüklemini MAC slot döngüsüne bağlamak. |
| Yazar | `src/ran/mac/slot/` (bağlama `qos_bind*`'ta; R13'ün `MacSlot` ve `Bearers`'ında çağrı yerleri), `tests/ran/mac_slot_qos/` |
| Bağımlı | R13, V2 |
| Belge | `ran-protocols.md` 2.1, 2.4, 2.4.1, 2.11, 10.3 |
| Arayüz | `UeL2Config.channels[].qos` ve DRX profili ile çalışan `ran-slot` işi; `GbrNotFulfilled`, `GbrFulfilled` olayları; `Bearers::tick()`, süresi dolup atılan SDU sayısını UE ve LCID ile verir (`ran-protocols.md` 2.4.1, PER) |
| Test, bağımsız referans | R13'ün 10⁶ slotluk benzetimi ses akışları ve DRX ile yinelenir; R8'in çakışma denetçisi. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 13.1'in GBR satırı slot döngüsünde geçer; DRX'te uyuyan UE'ye DCI yazılmaz; slot işi süresi yeniden ölçüldü |

#### K20 · Ağ hazırlığı ve systemd birimleri

| | |
|---|---|
| Amaç | `net.sh`, birimler ve bütün ağı root'suz kuran test betiği. |
| Yazar | `scripts/host/net.sh`, `scripts/host/systemd/gstack-net.service`, `scripts/host/systemd/gstack-core.service`, `scripts/test/netns.sh`, `tests/core/net/` |
| Bağımlı | K14 |
| Belge | `core-network.md` 6.6, 6.7; `ims.md` 6.6, 10.1; `platform.md` 2.8, 9 |
| Arayüz | `net.sh {check\|apply\|revert}`; `netns.sh`: TUN, `veth`, nftables ve XFRM'i `unshare -Urn` içinde kurar |
| Test, bağımsız referans | `net.sh` ad alanında koşar; Docker, ufw ve yabancı `policy drop` zinciri taklit edilir; her TUN için `iifname "<tun>" udp dport 2152 drop` kuralı forward ve input zincirlerine, `iifname "<tun>" sctp dport 38412 drop` input zincirine yazılır; `ims.enabled` açıksa `gstun1`'de P-CSCF'nin korumalı portlarına (5100–5163, 6100–6163; UDP ve TCP) `meta secpath missing drop` kuralı input zincirine yazılır, output zincirine aynı portlardan çıkana `rt ipsec missing drop` yazılır (`core-network.md` 6.7); iki yönde de ESP'siz paketin atıldığı ve ESP'li kaydın sürdüğü denetlenir; UE'den gNB'nin 2152'sine, UPF'nin arayüz adresindeki 2152'ye ve AMF'nin 38412'sine gönderilen paketle sınanır (`core-network.md` 6.7); birimler `systemd-analyze verify` ile denetlenir. Makineye uygulama H11'dedir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `apply` iki kez koşunca fark üretmez, `revert` sonrası iz kalmaz |

**`core.yaml`'ın kurulumu.** `gstack-core.service` ve `gen_site.py` (`ims.md` 6.3) aynı dosyayı okur: `/opt/gstack/configs/core/core.yaml`. K14'ün yazdığı dosya root'a ait kurulur. `platform.md` 2.8'deki komutlardan sonra deponun kökünde, dosya her değiştiğinde yeniden:

```sh
sudo install -d -o root -g root -m 755 /opt/gstack/configs/core
sudo install -o root -g root -m 644 configs/core/core.yaml /opt/gstack/configs/core/
```

#### K18 · IMS'in çekirdek sürecine bağlanması

| | |
|---|---|
| Amaç | `dia` sunucusunun `core-ctrl` `epoll`'una ve NF arayüzlerine bağlanması. |
| Yazar | `src/core/app/ims_bind*`, `tests/core/ims_bind/` |
| Bağımlı | K14, K15 |
| Belge | `core-network.md` 7.2, 7.4, 7.5, 8.2; `ims.md` 6.5, 7 |
| Arayüz | `ims.*` anahtarları; `ImsStateSink`'in dört alıcısı, `AfEventSink`, `ImsDeregistration` yolları |
| Test, bağımsız referans | Sahte Diameter ucu (K23) ve sahte gNB (S6) ile: bağ kurma, kopma, `down_hold_s`, P-CSCF kurtarması. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `ims.enabled: false` iken davranış K14 ile aynı; `link_lost` → `down` → `up` sırası dört alıcıda testli |

#### R15 · Yeniden kurma ve anahtar yenileme el sıkışması

| | |
|---|---|
| Amaç | 9.5'in SLOT, UP ve CP thread'leriyle zorlanması. |
| Yazar | `tests/ran/reestablish/` |
| Bağımlı | R9, R13, R14, R16, V3 |
| Belge | `ran-protocols.md` 4.5, 6.5, 9.5, 9.5.1, 13.1 |
| Arayüz | Yalnızca test |
| Test, bağımsız referans | Sahte UE, doygun AM trafiği, rastgele komut sırası, dolu halka; denetlenen koşullar R14'ün ihlal listesidir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 10⁵ olayda yarış, kayıp ve yineleme 0; anahtar ve COUNT başına tek içerik. R3, R4, R9, R16 yazarlarından farklı bir geliştirici yazdı |

#### J4 · GPU ön ucu: PUSCH

| | |
|---|---|
| Amaç | `G_UF`'nin PUSCH düğümleri (kestirim, eşitleme, demodülasyon, ters rate matching) ve `G_UC`'nin `uci_decode` düğümü. |
| Yazar | `src/phy/cuda/kernels/pusch*`, `src/phy/cuda/kernels/uci_decode.h`, `src/phy/cuda/kernels/rate_recover.h`, `tests/phy/cuda/pusch/` |
| Bağımlı | J1, J3, P5, P8, P12 |
| Belge | `orin-nx.md` 4.4, 4.9, 4.13, 7.3; `phy.md` 3.3, 6.1 |
| Arayüz | Çekirdek gövdeleri; `PuschResult` (DTX kararı GPU'da). `rate_recover` yalnız `cb[]` listesindeki CB'leri işler: çözülmüş CB atlanır, yalnız birleştirilecek CB toplanır |
| Test, bağımsız referans | T3 vektörleri; `CpuL1`'in skaler eşi; `HostRuntime`'ın üç kipinde. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. LLR farkı ≤ 1; ters rate matching ve HARQ toplama bit bit aynı; DTX'te yumuşak tampon değişmez |

### Dalga 8: gNB thread'leri, çekirdeğin ve IMS'in kabulü

#### V5 · ROHC

| | |
|---|---|
| Amaç | librohc uyarlayıcısı; `ran-up`'a ve test UE'sinin ses taşıyıcısına bağlanması. |
| Yazar | `src/ran/pdcp/rohc/`, `src/ran/up/rohc_bind*`, `src/sim/voice/rohc_bind*`, `tests/ran/rohc/` |
| Bağımlı | R4, R16, S7 |
| Belge | `ran-protocols.md` 4.5, 4.6, 6.8.2, 13.1; `platform.md` 6.3 |
| Arayüz | `IHeaderCompressor`; librohc derlenmemişse gNB `headerCompression = notUsed` ile çalışır |
| Test, bağımsız referans | IPv4/IPv6 × RTP/UDP, %0–10 kayıp. librohc iki uçta da aynıdır; bağımsız denetim Wireshark (V4) ve telefonladır (H8). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. H1'i (`libpcap-dev`) bekler; çalışma anında bellek ayırma 0 |

#### K21 · Çekirdeğin hata senaryoları

| | |
|---|---|
| Amaç | `core-network.md` 7.4 tablosunun satır satır sınanması. |
| Yazar | `tests/core/failure/` |
| Bağımlı | K14, K20, S6 |
| Belge | `core-network.md` 7.3, 7.4, 9.2 |
| Arayüz | Yalnızca test |
| Test, bağımsız referans | Sahte gNB (S6); süreçler `kill -9` ile öldürülür, veritabanı ve soket hataları enjekte edilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 7.4'ün her satırı bir test; IMS satırları K17'dedir. K9, K14 ve K19 yazarlarından farklı bir geliştirici yazdı |

#### G1 · gNB thread gövdeleri

| | |
|---|---|
| Amaç | `ran-slot`, `ran-up` ve `ran-cp` thread'lerini halkalara, `Notifier`'lara ve zamanlayıcılara bağlamak. |
| Yazar | `src/gnb/threads/`, `tests/gnb/threads/` |
| Bağımlı | C3, C4, F4, R9, R10, R16, R17, V1, V3 |
| Belge | `platform.md` 2.4, 3.5, 4.9; `ran-protocols.md` 9, 10.2, 11; `phy.md` 6.1 |
| Arayüz | Üç thread'in giriş işlevleri; `epoll` döngüsü (`ran-cp`), sıra bırakma (`ran-slot`) |
| Test, bağımsız referans | Sahte L1 ve sahte AMF ile bağlanma sırasının 23 adımı (`ran-protocols.md` 6.3), halka dolması, UE silme. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Kayıttan veriye bütün akış sahte L1 üzerinde geçer; metrik ve iz noktaları bağlı |

#### I1 · Çekirdek birlikte çalışma: UERANSIM ve PacketRusher

| | |
|---|---|
| Amaç | Çekirdeğin bağımsız gNB ve UE'lerle kabulü. |
| Yazar | `tests/e2e/interop_core/`, `tests/vectors/nas/` |
| Bağımlı | K14, K20, T5 |
| Belge | `core-network.md` 9.3 |
| Arayüz | Tek komutla koşan betikler, kayıt dosyaları |
| Test, bağımsız referans | Bağımsız referans: UERANSIM 3.4.0, PacketRusher 2.0.0 (T5). UERANSIM'in hazır yapılandırması AMF'yi 127.0.0.5:38412'de arar; betik `n2.address`'i 0.0.0.0 değil 127.0.0.5 yapar. Kaydedilen NAS mesajları K2'nin gerileme verisi olur. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 9.3'teki 1, 2 ve 4 numaralı ölçütler geçer; 24 saatlik 3 numara E1'dedir |

#### K17 · Çekirdek ve IMS'in birlikte kabulü

| | |
|---|---|
| Amaç | `gstack-core`, Kamailio, sahte gNB ve iki `ims_client` ile kayıt, yenileme, arama ve hata yolları. |
| Yazar | `tests/ims/acceptance/` |
| Bağımlı | K16, K18, K20, S6 |
| Belge | `ims.md` 2, 3, 6.6, 10.1; `core-network.md` 1.3, 7.4 |
| Arayüz | Tek komutla koşan betikler; `ip xfrm`, SIP ve Diameter kayıtları |
| Test, bağımsız referans | Bağımsız referans: Kamailio. İki uç birbirinin SA'sını XFRM ile doğrular; kayıtlar `tshark` ile çözülür (H1). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `ims.md` 10.1'in 1–4 ve 7. ölçütü geçer. 5 ve 6. ölçüt (`kill -9` sonrası systemd ile dönüş) H11'den sonra kapanır; ondan önce aynı sıra betikle sınanır |

#### P17 · L1 kıyaslama tabanı

| | |
|---|---|
| Amaç | Slot adımlarının süresini ölçmek ve gerileme tabanını yazmak. |
| Yazar | `tests/bench/l1/`, `tests/bench/ldpc_neighbor/`, `tests/bench/baseline/`, `tests/hw/ldpc_with_stream/` |
| Bağımlı | P14, P15, F3, C3 |
| Belge | `phy.md` 5.1, 5.3, 5.4; `platform.md` 2.6, 7.2, 7.5 |
| Arayüz | `stage_us` ölçümü, komşu yük testi (7.5, aşama 1), `baseline/i7-1355u.json` |
| Test, bağımsız referans | Çevrim olarak ölçülür, sabit frekansa hesapla çevrilir; yalıtılmış sistemdeki kabul H3'tedir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 5.4 hedef tablosunun her satırı ölçüldü; aşan blok için ayrı iş açıldı |

#### J6 · `CudaL1` sınıfı

| | |
|---|---|
| Amaç | `L1` arayüzünün GPU gerçeklemesi: `l1-dl` ve `l1-ul` gövdeleri, HARQ kayıtları, çizge örneklerinin sahipliği, bekleyen UL işlerinin ortak yineleme planı (`plan_ul`, GPU süre ölçütüyle), süre sınırı, iptal. |
| Yazar | `src/phy/cuda/cuda_l1*`, `tests/phy/cuda/l1/` |
| Bağımlı | J2, J3, J4, J5, P18 |
| Belge | `orin-nx.md` 4.1, 4.2, 4.4, 4.5, 4.6, 4.7, 4.8, 4.10, 4.11, 4.13, 6.2; `phy.md` 6.1, 6.4, 6.5 |
| Arayüz | `l1_backend: cuda`. Slot başına DL'de 1, UL'de en çok 3 başlatma: `G_UF`, `G_UC`, çözülecek CB varsa `G_LD`'nin yükü kapsayan en küçük türü. Metrikler: `ldpc_iter_capped`, `gpu_instance_busy` |
| Test, bağımsız referans | P18'in `test_l1_backend` programı `HostRuntime` ile, üç kipte; gecikme rastgele eklenir. Sahiplik: posta kutuları gelmeden örnek yeniden yazılmaz; kısmen çözülmüş TB'nin yeniden iletiminde yalnız kalan CB'ler işlenir. Ortak plan (`orin-nx.md` 7.3): art arda iki ağır UL slotunda (40 MHz, 46 satır) LDPC süresi tablodan verilir; T8 = 380, 440, 510, 600, 664, 740 ve 800 µs'de iki slotun sınırı 8/8, 7/7, 6/6, 5/5, 5/4, 4/4 ve 5/çözülmez olur. T8 = 664 µs'de ikinci slotun isteği yoksa veya geç gelirse birinci slot 7 alır; ikinci slotun örnekleri kaybolursa birincinin sınırı sürerken 5'ten 7'ye, birinci slot 3. yinelemede biterse ikincinin sınırı 4'ten 6'ya çıkar. Plan işlevi rastgele yükte (4…8)² taramasıyla karşılaştırılır. `Released` ile kapanan örnek yeniden alınınca yeni TB olağan bildirilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: yalnızca 4.11'deki üç CUDA çağrısı izinli; kalanında `rt_guard` ihlali 0 · bağımsız denetim kapandı. P18'in bütün `L1` satırları geçer: `CpuL1` ile aynı vektör, aynı ölçüt. Bekleyen TB'lerin tümü 4 yinelemeyle birlikte sığıyorsa hiçbiri süre sınırına düşmez ve en düşük sınır olabilecek en yüksek değerdedir; planın kabul etmediği TB `pusch_due`'dan önce `deadline_hit` ile bildirilir, DL ve UCI gecikmez |

#### J11 · Bütün çizgelerin CUDA derlemesi ve yük denemesi

| | |
|---|---|
| Amaç | DL, ön uç ve UCI çekirdeklerinin sarmalayıcıları; çizgelerin GPU'yu paylaşmasını ölçen denemeler. |
| Yazar | `src/phy/cuda/cuda_runtime.cu` (J3–J5 çekirdeklerinin sarmalayıcıları), `src/tools/gpu_probe/graphs*` |
| Bağımlı | J3, J4, J5, J7 |
| Belge | `orin-nx.md` 3.2, 4.3, 4.4, 4.6, 4.10, 6.4, 7.1, 7.3 |
| Arayüz | `gstack-gpu-probe`: O-4 (LDPC çalışırken `G_DL`) ve O-6 (`G_DL`, `G_UF`, `G_UC` tek başına) |
| Test, bağımsız referans | `nvcc-check` preset'i ve `check_ptxas.py`, bütün çekirdeklerle. Çalıştırma H10'dadır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: yalnızca 4.11'deki üç CUDA çağrısı izinli; aygıtta H10'da sınanır · bağımsız denetim kapandı. Dört çizgenin bütün çekirdekleri `nvcc` ile uyarısız derlenir, 4.6 kaynak sınırları tutar |

### Dalga 9: `gstack-gnb`

#### G2 · `gstack-gnb` uygulaması

| | |
|---|---|
| Amaç | L1, L2, L3 ve radyonun tek süreçte kurulması; radyo ve hücrenin yeniden başlatılması. |
| Yazar | `src/gnb/app/`, `scripts/host/systemd/gstack-gnb.service`, `tests/gnb/app/` |
| Bağımlı | G1, P14, P15, F3, F5 |
| Belge | `platform.md` 1.3, 2.8, 3.5, 4.7, 4.9, 6.1; `phy.md` 6.4, 6.5; `ran-protocols.md` 7.1 |
| Arayüz | `gstack-gnb`; açılış sırası, `L1Ports` kurulumu, `l1_backend` seçimi, radyo durum makinesinin yeniden başlatma yolu |
| Test, bağımsız referans | `stepped` ve `realtime` kipte açılış, hücre yayını, Stop, radyo yeniden başlatma, AMF kopması. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. Yayınlanan hücrenin MIB ve SIB1'i S2 ile çözülür; süreç kapanışında sızıntı 0 |

### Dalga 10: uçtan uca, ilk kabul

#### S5 · `gstack-sim` ve uçtan uca CI testleri

| | |
|---|---|
| Amaç | Test UE'si, gNB ve çekirdeğin `stepped` kanalda tek komutla koşması. |
| Yazar | `src/sim/app/`, `configs/sim/`, `tests/e2e/sim/` |
| Bağımlı | S2, S8, S3, S4, S9, S7, G2, K14, K20 |
| Belge | `platform.md` 3.2, 3.3, 6.2, 7.1; `ran-protocols.md` 13.4 |
| Arayüz | `gstack-sim`: 1–32 UE, senaryo dosyası, kayıp ekleme, trafik kaynağı; PGO eğitim yükü |
| Test, bağımsız referans | Gerileme testidir, uygunluk kanıtı sayılmaz (Bölüm 2). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) ve `tsan` temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 20 ve 40 MHz'te kayıt, iki oturum, iki yönlü veri, idle, paging, yeniden kurma; CI süresi ölçüldü |

#### I3 · OAI nrUE ile uçtan uca veri, 20 MHz

| | |
|---|---|
| Amaç | gNB ve çekirdeğin bağımsız bir UE ile ilk kabulü. |
| Yazar | `tests/e2e/interop_nrue/` |
| Bağımlı | G2, K14, K20, F5, T5 |
| Belge | `ran-protocols.md` 13.3, 13.4; `phy.md` 8.1, 8.2 |
| Arayüz | Tek komutla koşan betik; MAC, NGAP ve N3 kayıtları |
| Test, bağımsız referans | Bağımsız referans: OAI nrUE (T5), ZMQ köprüsü üzerinden; kayıtlar `tshark` ile çözülür (H1). nrUE ad alanında CAP_SYS_NICE düşürülerek başlatılır (`roadmap.md` 3); ilk hücre aramasından önce 100 çerçeve (1 s) atar, betiğin süre sınırları bunu sayar; örnek akışı kesilince SIGKILL ile sonlandırılır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Kayıt, PDU oturumu, `ping`, iki yönde `iperf3`; NEA0/1/2 × NIA1/2; Wireshark'ta "Malformed" ve bütünlük hatası 0 |

#### J9 · Orin NX yerleşimi

| | |
|---|---|
| Amaç | Thread planları, güç kipi, eksik üç çekirdek modülünün (`esp4`, `seqiv`, `nft_ct`) derleme yordamı, aygıtta kurulum denetimi. |
| Yazar | `configs/host/orin-nx.yaml`, `configs/host/orin-nx-cpu.yaml`, `scripts/host/orin/`, `tests/common/orin_plan/` |
| Bağımlı | C4, G2, K20, J8 |
| Belge | `orin-nx.md` 1.4, 2, 6.1, 6.3, 8; `platform.md` 2.8, 4.9 |
| Arayüz | İki plan (`CudaL1`; GPU'suz 20 MHz), `scripts/host/orin/modules.sh`: üç modülü çalışan çekirdek sürümü için derler, kurar ve yükler; `check` kipi üçünün de bulunduğunu denetler |
| Test, bağımsız referans | Planlar `ThreadPlan` denetiminden geçer; betikler `check` kipinde dizüstünde kuru koşar. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. `aarch64-cross` çekirdek testleri qemu altında, `unit` ve `sim`'in tamamı CI'nın arm64 işinde geçer (`platform.md` 7.4); aygıt gerektiren adımlar H10'a yazıldı |

### Dalga 11: uçtan uca, tam kabul

#### I2 · gNB birlikte çalışma: Open5GS ve free5GC

| | |
|---|---|
| Amaç | N2 ve N3'ün bağımsız çekirdeklerle kabulü. |
| Yazar | `tests/e2e/interop_ran/` |
| Bağımlı | G2, S5, I3 |
| Belge | `ran-protocols.md` 6.8.3, 13.3, 13.4; `ims.md` 6.1 |
| Arayüz | Tek komutla koşan betikler |
| Test, bağımsız referans | Bağımsız referans: Open5GS 2.8.0, free5GC 4.3.0 (T5; free5GC UPF'sinin `gtp5g` modülü H2'dedir); UE olarak nrUE ve `gstack-sim`. VoNR'da akışlar Open5GS PCF'sinin N5 ucundan tetiklenir (Rx değil; `ims.md` 6.1). |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. NG Setup, kayıt, oturum, veri, bırakma, reset iki çekirdekle de geçer; Open5GS ile 5QI 1 ve 5QI 2 akışı 500 kez eklenip silinir (13.4, adım 6) |

#### I4 · OAI nrUE ile 40 MHz ve hata yolları

| | |
|---|---|
| Amaç | Hız, kayıp, yeniden kurma ve tekrar testleri. |
| Yazar | `tests/e2e/interop_nrue_stress/` |
| Bağımlı | I3 |
| Belge | `ran-protocols.md` 13.4 |
| Arayüz | Tek komutla koşan betikler |
| Test, bağımsız referans | Bağımsız referans: OAI nrUE (T5); kayıp `erase_probability` ile verilir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 40 MHz'te örnek zamanıyla DL ≥ 138 Mb/s, UL ≥ 29 Mb/s; RLF ve yeniden kurma; 1000 bağlan/ayrıl; sızıntı 0 |

#### V4 · Yazılım radyo kanalında sesli arama

| | |
|---|---|
| Amaç | İki UE arasında ve test numarasına uçtan uca VoNR araması. |
| Yazar | `tests/e2e/interop_voice/`, `tests/e2e/voice/` |
| Bağımlı | I3, S5, V5, K17 |
| Belge | `ims.md` 2, 3, 10.1; `ran-protocols.md` 6.8, 13.4; `core-network.md` 1.3 |
| Arayüz | Tek komutla koşan betikler; RTP kayıp ve gecikme raporu |
| Test, bağımsız referans | Bağımsız referans: iki OAI nrUE + `ims_client`, ortada Kamailio. ROHC yalnızca `gstack-sim` ile koşar ve kayıt Wireshark ile çözülür. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Kayıt, arama, iki yönlü RTP, bırakmada 5QI 1 akışı silinir; 500 akış ekleme/silme; doygun veri altında kayıp ≤ %1 |

#### E1 · Süre bütçesi ölçümü

| | |
|---|---|
| Amaç | `realtime` kanalda slot adımlarının ölçülmesi; PGO ve LTO kararı. |
| Yazar | `tests/e2e/realtime/`, `scripts/test/hw_loopback.sh` |
| Bağımlı | S5, P17 |
| Belge | `platform.md` 2.6, 2.7, 6.2, 7.2 |
| Arayüz | Bütçe raporu: 2.6'nın her adımı, p99,99 ve en çok |
| Test, bağımsız referans | Ölçütler `platform.md` 2.6 ve 7.2'dendir; yalıtımsız sistemde sonuç kabul sayılmaz, kabul H3'tedir. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: `rt_guard` ihlali 0 · bağımsız denetim kapandı. 20 ve 40 MHz `realtime`, birer saat: `dl_slot_missed`, `deadline_hit` ve `sched_late` kaydedildi, her birinin kaynağı yazıldı; PGO kararı ölçümle verildi |

#### E2 · Uzun koşular

| | |
|---|---|
| Amaç | `soak.sh` ve 24 saatlik kararlılık koşuları. |
| Yazar | `scripts/test/soak.sh`, `tests/e2e/soak/` |
| Bağımlı | I1, I3 |
| Belge | `platform.md` 7.2, 7.3; `core-network.md` 9.3; `ran-protocols.md` 13.4 |
| Arayüz | `soak.sh <süre> <config>`: metrikleri her dakika denetler, ilk ihlalde izi saklar |
| Test, bağımsız referans | UERANSIM ile çekirdek, nrUE ile bütün sistem; telefonlu koşu H9'dadır. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. İkisinde de 24 saat: süreç yeniden başlamaz, RSS artışı ≤ %1, beklenmeyen kayıp 0 |

#### J10 · `CudaL1` ile uçtan uca, aygıtsız

| | |
|---|---|
| Amaç | Bütün sistemin `l1_backend: cuda` ve `HostRuntime` ile koşması. |
| Yazar | `tests/e2e/cuda_host/` |
| Bağımlı | J6, S5, I3 |
| Belge | `orin-nx.md` 7.3; `phy.md` 8.2; `ran-protocols.md` 13.4 |
| Arayüz | Tek komutla koşan betikler; `HostRuntime` `ordered` kipte |
| Test, bağımsız referans | Bağımsız referans: OAI nrUE (T5), I3'ün betikleriyle; `gstack-sim` senaryoları. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 20 MHz'te kayıt, PDU oturumu, iki yönlü veri `CudaL1` ile geçer; `CpuL1` ile aynı ölçütler |

### Dalga 12: son kabul

#### Z1 · Son kabul: x86

| | |
|---|---|
| Amaç | `roadmap.md` 1'in 1–5. satırlarının tek komutla, temiz bir derlemeden koşulması. |
| Yazar | `scripts/test/acceptance.sh` |
| Bağımlı | P16, R15, K21, I1, I2, I4, V4, E1, E2 |
| Belge | `platform.md` 7.1, 7.2; `ran-protocols.md` 13.4; `ims.md` 10.1; `core-network.md` 9.3; `phy.md` 8.2, 8.4 |
| Arayüz | `acceptance.sh`: her satır için geçti/kaldı ve kanıt dosyası |
| Test, bağımsız referans | Bütün bağımsız karşı uçlar; hiçbir ölçüt kodun yazarınca koşulmaz. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. 1–5. satırlar geçer |

#### Z2 · Son kabul: Orin NX, aygıtsız

| | |
|---|---|
| Amaç | `roadmap.md` 1'in 6. satırının GPU'suz kısmı. |
| Yazar | `scripts/test/acceptance_orin.sh` |
| Bağımlı | J8, J9, J10, J11 |
| Belge | `orin-nx.md` 7.3; `phy.md` 8.2 |
| Arayüz | `acceptance_orin.sh`: `test_l1_backend`, uçtan uca `HOST` koşusu, `nvcc-check`, aarch64 testleri |
| Test, bağımsız referans | OAI nrUE; T1–T3 vektörleri. |
| Bitiş | Derleyici uyarısı yok · birim testler geçer · `asan` (ASan + UBSan) temiz · clang-format uygun · RT yasakları: F öncelikli thread'de koşan kod yok · bağımsız denetim kapandı. Aygıtsız sınanabilen her şey geçer; aygıt kısmı H10'a kalır |

---

## 5. ZMQ köprüsünün konuşacağı davranış

F5'in karşı ucu OAI'nin ZMQ aygıtıdır ([OAI-ZMQ]): alıcı REQ, verici REP soketidir; alıcı 1 bayt ister, yanıt `cf32` örnek dizisidir; zaman damgası taşınmaz, süreklilik örnek sayısıyla sağlanır; akış başladıktan sonra yeniden bağlanılmaz.
