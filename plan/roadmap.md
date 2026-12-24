# gStack Yol Haritası

İş paketleri ve dalgalar [work-packages.md](work-packages.md)'dedir. Bütün resim: [architecture.md](../docs/architecture.md).

---

## 1. Son ölçüt

Proje, aşağıdaki altı satırın tümü geçince biter:

| # | Ölçüt | Kanıt | Kapatan |
|---|---|---|---|
| 1 | gNB + çekirdek ağ, yazılım radyo kanalında: kayıt, PDU oturumu, iki yönlü veri; 20 ve 40 MHz | OAI nrUE ile; Wireshark'ta "Malformed" ve bütünlük hatası 0 (`ran-protocols.md` 13.4, adım 2–4) | I3, I4 |
| 2 | gNB + çekirdek ağ + IMS, yazılım radyo kanalında: IMS kaydı, iki yönlü sesli arama, aramadan sonra 5QI 1 akışının silinmesi | İki nrUE, `ims_client`, Kamailio (`ims.md` 10.1; `ran-protocols.md` 13.4, adım 6) | K17, V4 |
| 3 | gNB ve çekirdek, başkasının yazdığı karşı uçlarla ayrı ayrı çalışır | Open5GS (ses akışları dahil), free5GC; UERANSIM, PacketRusher (`ran-protocols.md` 13.3, 13.4; `core-network.md` 9.3) | I1, I2 |
| 4 | L1, standardın alıcı ve verici sınırlarını tutar | `phy.md` 8.2–8.4 | P16 |
| 5 | Bütün testler geçer: `unit`, `fuzz`, `sim`; `asan` ve `tsan` temiz | `platform.md` 7.2 | S5, K21 ve bütün paketler |
| 6 | Orin NX'in `CudaL1`'i, `CpuL1` ile aynı test programından ve aynı vektörlerden geçer | `phy.md` 8.2, "Arka uçların ortak testleri"; `orin-nx.md` 6.4, O-10 | J6, J10 (GPU'suz); H10 (aygıtta) |

Kendi test UE'miz (`src/sim`) hiçbir satırı tek başına kapatmaz (`work-packages.md` 2).

**Orin NX'te 40 MHz'in çalışacağı kanıtlı değildir; aygıtta ölçülecektir.** Aygıtta henüz ölçüm yapılmadı. Hesap (`orin-nx.md` 6.2; GPU 1173 MHz, LDPC verimi η = 0,3 varsayımı):

| Yük | 20 MHz | 40 MHz |
|---|---|---|
| İlk iletim | 8 yineleme sığar | 8 yineleme sığar |
| En ağır yük: art arda iki UL slotunda 4. iletim (46 satır) | 8 yineleme sığar | **8 yineleme sığmaz**: ortak planla birinci slot 5, ikinci slot 4 yineleme alır, ikisi de çözülür; 8 için η ≥ 0,50 gerekir |

- Kararı O-5 verir (`orin-nx.md` 6.4): 46 satırlık bir CB'nin 8 yinelemesi ≤ 400 µs ise 40 MHz kısıtsız açılır; 400–528 µs arasında art arda iki ağır slotta yineleme 8 / 7 … 6 / 6'ya inerek, 528–786 µs arasında UL slotu başına 8 CB sınırıyla (UL tepe hızı 45,1 yerine 25,8 Mb/s) açılır; daha uzunsa 40 MHz açılmaz. CB sınırı olmasaydı 777 µs'nin üstünde ikinci slot çözülmezdi. η = 0,3'ün karşılığı 664 µs'dir.
- Orin NX'in ilk hedefi bu yüzden 20 MHz'tir. 1–5. satırlar x86'ya aittir, bu sonuca bağlı değildir.

---

## 2. Aşamalar

| Aşama | İçerik | Paketler | Bitiş ölçütü |
|---|---|---|---|
| 0. Tasarım | `docs/` belgeleri | — | Belgeler arasında çelişki kalmaz; arayüz blokları g++ 11.4 ile derlenir |
| 1. Temel | Derleme iskeleti, `src/common`, karşı uçların derlenmesi | Dalga 1: B1, C1–C8, T5 | Bütün preset'ler çalışır; kripto ve ASN.1 dış vektörlerle bit bit eşit; halkalar ve işçi havuzu TSan altında temiz |
| 2. Yapı taşları | Arayüzler, yazılım radyo kanalı, L1 çekirdekleri, L2/L3 varlıkları, NF'ler | Dalga 2–5 (S, V, J ve K15–K23 dışında) | Her çekirdek ve codec bağımsız referansıyla eşleşir; her durum makinesinde tanımsız geçiş 0 |
| 3. Katmanlar | `CpuL1`, MAC slot döngüsü, `ran-up`, `gstack-core`, `gstack-gnb` | P14–P18, R13–R17, K14, K20, K21, S6, G1, G2, I1 | L1 `phy.md` 8.4 sınırlarını, MAC 10⁶ slotluk benzetimi, çekirdek kendi hata senaryolarını ve UERANSIM ile PacketRusher ölçütlerini geçer |
| 4. Uçtan uca veri | Test UE'si, OAI nrUE, Open5GS, free5GC, uzun koşular | S1–S5, S7–S9, I2, I3, I4, E1, E2 | Son ölçütün 1, 3, 4 ve 5. satırı |
| 5. Uçtan uca ses | PCF, GBR akış, Diameter, Kamailio, ROHC, anahtar yenileme | K5, K7, K10–K12, K15–K18, K22, K23, V1–V5 | Son ölçütün 2. satırı |
| 6. Orin NX | `CudaL1`: GPU çekirdekleri, konak yürütücüsü, CUDA çalışma zamanı; NEON çekirdekleri; yerleşim | J1–J11 | `test_l1_backend` ve 20 MHz uçtan uca benzetim `CudaL1` ile dizüstünde geçer; çekirdekler `nvcc` ile uyarısız derlenir. Aygıt kısmı ve 40 MHz kararı H10'dadır |
| 7. Kullanıcıyla | Kurulum, SDR, SIM, telefon, dayanıklılık, Orin NX aygıtı | H1–H11 | Bölüm 4 |

- Aşama 3, 4 ve 5'in paketleri dalgalara göre iç içe yürür; aşama, ölçütün kapandığı yerdir.
- Aşama 6, x86 yolunu geciktirmez: `L1` arayüzü (`phy.md` 6.5) donduktan sonra koşut ilerler; hiçbir x86 paketi J paketlerini beklemez.
- Kapanış iki koşudur: Z1 (x86, 1–5. satır) ve Z2 (Orin NX'in aygıtsız kısmı). Z1, J paketlerini beklemez. Kullanıcıya kalan yalnızca Aşama 7'dir.

---

## 3. Uçtan uca benzetimin ortamı

- Bütün süreçler (gNB, çekirdek, nrUE, Kamailio, SIP istemcileri) `unshare -Urn` ile açılan ağ ad alanında koşar; SDR ve root gerekmez (root isteyen kurulumlar H1, H2 ve H11'dedir).
- Ölçüm (2026-12-23, çekirdek 6.8.0-149-generic, root'suz): `unshare -Urn` içinde SCTP ilişkisi (127.0.0.1:38412), 127.0.0.1 ve 127.0.0.2'de iki ayrı UDP 2152 soketi, TUN (`ip tuntap add`), `veth`, nftables `masquerade` kuralı ve ESP taşıma kipinde XFRM SA'sı (`ip xfrm state add`) kuruldu. Kamailio ad alanında kayıt ve arama ile denendi (`ims.md` 6.7).
- OAI nrUE ad alanında açılır ve ZMQ'dan 23,04 MS/s örnek akışını alır (ölçüm: `scripts/test/peers/check_peers.sh`, hücresiz gürültüyle; hücreyle ilk deneme I3'tedir). Ad alanının root'u CAP_SYS_NICE taşır ve nrUE bu yetkiyle gerçek zaman önceliği ister; `setpriv --bounding-set -sys_nice --inh-caps -sys_nice` ile yetkisiz başlatılır.
- Kanal adımlıdır (`stepped`, `platform.md` 3.3): 40 MHz hız ölçütleri duvar saatiyle değil örnek zamanıyla hesaplanır. Gerçek zaman kabulü H3 ve H9'dadır.

---

## 4. Kullanıcıyla yapılacak

Kod işi değildir; root, donanım, SIM, telefon veya kullanıcı kararı ister.

| # | Adım | Bekleyen | Dayanak |
|---|---|---|---|
| H1 | Dizüstüne paket kurulumu (root): `libpcap-dev`, `libmnl-dev`, `tshark`, `sip-tester`; `cuda-nvcc-13-2` ve `cuda-cudart-dev-13-2`. Ayrıca `platform.md` 2.8'deki `install` komutları: root'a ait `/opt/gstack`, içinde `scripts/host` ve `configs/host`. Ardından `ims.md` 6.2'deki komutlar: `build_kamailio.sh`'ın kullanıcı olarak derlediği Kamailio, `scripts/ims/gen_site.py` ve `configs/kamailio`. Hepsi root'a aittir, kullanıcı `/opt/gstack` altında hiçbir şeyi yazamaz | K16 (ardından K15, K18, K17, V4), V5, K23, J7 (ardından J11); I3 (ardından I4, J10, E2) | `platform.md` 2.8, 6.3, 10 (P3); `ims.md` 6.2, 10.1; `core-network.md` 9.2; `orin-nx.md` 7.4 |
| H2 | free5GC 4.3.0 UPF'sinin `gtp5g` çekirdek modülü (root) | I2'nin free5GC kısmı | `ran-protocols.md` 13.3, 15 (K3); [FREE5GC-BLD] |
| H3 | Konak ayarları (root, yeniden başlatma), sırası aşağıda: ayrı GRUB girdisi, `rt.sh apply`; ardından 1 saatlik uyanma gecikmesi kabulü | E1'in kabulü, H5 | `platform.md` 2.7, 2.8 |
| H4 | Telefon modeli, SIM türü ve ADM anahtarı, PLMN; SIM'in programlanması | H7, H8 | `core-network.md` 4.1, 4.2, 10; `ims.md` 5, 11 |
| H5 | B206mini-i'nin bağlanması: `gstack-radio-probe`, 40 dB zayıflatıcıyla TX/RX kalibrasyonu, 10 MHz referans kararı | H6 | `platform.md` 1.4, 3.4, 7.2, 10 |
| H6 | Taşıyıcı frekansı ve yayın izni; çıkış gücünün ölçülüp SIB1 güç alanlarına yazılması | H7 | `phy.md` 9; `ran-protocols.md` 6.1, 15 |
| H7 | Telefonla veri: önce kablolu, sonra havadan; kayıt, internet, idle, paging, uçak modu 50 kez | H8, H9 | `ran-protocols.md` 13.4, adım 5; `core-network.md` 9.4, aşama 1 |
| H8 | Telefonla ses: ilk REGISTER'daki algoritmaların kaydı, IMS kaydı, giden ve gelen arama, 60 dakikalık arama | — | `ims.md` 10.2; `core-network.md` 9.4, aşama 2 |
| H9 | Dayanıklılık: 20 MHz'te 24 saat, sonra 40 MHz | — | `platform.md` 7.2, 7.3 |
| H10 | Orin NX: 40 W destekleyen taşıyıcı ve soğutucu, JetPack 7.2.2 kurulumu, üç çekirdek modülü (`esp4`, `seqiv`, `nft_ct`; root); ardından O-1…O-12. O-2 ve O-5, `CudaL1` bitmeden de koşar; 40 MHz'in açılıp açılmayacağını O-5 belirler. NVIDIA geliştirme kiti taşıyıcısıyla yalnızca 20 MHz | Son ölçütün 6. satırı | `orin-nx.md` 1.4, 1.6, 2.1, 2.4, 6.2, 6.4, 10 |
| H11 | Dizüstünde kalıcı kurulum (root): `net.sh apply`, systemd birimleri. K20 ve K16 bitince yapılabilir | K17'nin 5. ve 6. ölçütü, H7, H8 | `core-network.md` 6.7; `ims.md` 6.6; `platform.md` 9 |

- H1 olmadan Aşama 4 ve 5, H2 olmadan Aşama 4 kapanmaz. H1'in `libpcap-dev`, `libmnl-dev`, `tshark` ve `sip-tester` paketleri için geliştirme sırasında root gerekmez: Ubuntu'nun imzalı paketleri sisteme kurulmadan kullanıcı dizinine açılır (`work-packages.md` 3). H1 bu dördünün gerçek kurulumudur.
- **H3'ün sırası** (`P=/opt/gstack/configs/host/i7-1355u.yaml`):
  1. H1'deki `install` komutları (betik veya plan o günden beri değiştiyse yeniden).
  2. `/opt/gstack/scripts/host/rt.sh apply --dry-run $P`: değişecek her şeyi listeler, hiçbir şey yazmaz.
  3. `sudo /opt/gstack/scripts/host/rt.sh apply $P`: girdiyi ekler; saat, bellek ve kesme ayarları açık olan oturumda da hemen geçerli olur.
  4. `sudo grub-reboot gstack-rt`, sonra yeniden başlatma: menü gizli olduğu için girdi böyle seçilir. Yalnızca o açılış içindir; bir sonraki açılış yine normal girdidir.
  5. RT girdisinde yeniden `sudo /opt/gstack/scripts/host/rt.sh apply $P` (3. adımın ayarları yeniden başlatmada sıfırlandı), sonra `sudo prlimit --pid $$ --nice=30:30` (bu kabukta nice −10'a izin verir) ve `/opt/gstack/scripts/host/rt.sh check $P`: sapma kalmamalı. Uykudan uyanınca yine `check`.
  6. Kabul: aynı kabukta `gstack-rt-probe $P` (1 saat) ve `cyclictest` (`platform.md` 2.7).
  7. Bitince `sudo /opt/gstack/scripts/host/rt.sh revert`: ayarlar ve girdi kalkar. Yalnız ayarlar için `revert --runtime`; hücreyi birimlerle çalıştırınca bunu `gstack-rt.service` yapar.
- Root istemeyen karşı uçları (OAI nrUE, `nr_pucchsim`, UERANSIM, PacketRusher, Sionna, Open5GS, free5GC) kullanıcı kurmaz; T5 derler. Kamailio'yu da K16 derler, kullanıcıdan yalnızca root'a ait kurulumu istenir (H1).
- Depoya gönderme kullanıcı adımı değildir: denetimden geçen her iş otomatik gönderilir, CI her gönderimde koşar (`platform.md` 7.4).
- H3–H9 x86 dizüstündedir ve sırayladır. H10 onlardan bağımsızdır; O-1, O-2 ve O-5 için `CudaL1`'in bitmesi beklenmez (J7 yeter).
- H7 ve H8, standartla değil gerçek telefonla uyumu sınar; bulunan her hata önce başarısız olan bir testle depoya girer (`platform.md` 8.3, madde 2).

Kaynak: [FREE5GC-BLD] https://free5gc.org/guide/3-install-free5gc/
