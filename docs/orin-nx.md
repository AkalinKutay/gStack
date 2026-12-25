# gStack Orin NX Tasarımı

Kapsam: ikinci hedef olan NVIDIA Jetson Orin NX 16 GB. Donanım, yazılım tabanı, L1'i GPU'da çalıştıran `CudaL1`, NEON yedek yolu, thread yerleşimi, derleme, tek başına çalışma ve ölçüm planı. L1–L2 arayüzü ve L1 arka uç sınırı `phy.md` 6'da, ortak platform kuralları `platform.md`'dedir.

Gösterim:
- `[DG-PWR]` gibi kısaltmalar Bölüm 11'deki kaynak listesine bağlıdır.
- **hesap**: verilen formül ve varsayımla bulunan değer. **varsayım**: dayanağı olmayan, aygıtta ölçülecek girdi. **hedef**: tasarım sınırı. **karar**: tasarım seçimi. **ölçüm**: dizüstünde 2026-12-23'te yapılan ölçüm; komut Ek A'dadır.
- **Orin NX elde bağlı değildir. Bu belgede Orin NX'te ölçülmüş hiçbir süre yoktur.** GPU ve A78AE süreleri hesap veya hedeftir; başkalarının ölçümleri kaynağıyla verilir.

---

## 0. Sonuçlar

| Konu | Karar | Bölüm |
|---|---|---|
| Yazılım | JetPack 7.2.2 (Jetson Linux 39.2.2): Ubuntu 24.04, çekirdek 6.8.12, CUDA 13.2.2, g++ 13 | 2.1 |
| L1 | Tamamı GPU'da. `phy.md` 6.5'teki `L1` arayüzünün arkasında tek gerçekleme: `CudaL1` | 3, 4 |
| GPU dışında kalan slot bloğu | Yok; GPU'da süreyi kaçıracağı gösterilebilen blok bulunmadı | 3.2 |
| CPU'da kalanlar | UHD ve örnek dönüştürme, MAC, RLC, PDCP, SDAP, RRC, NGAP, GTP-U, çekirdek ağ, IMS | 3.1 |
| Boru hattı | Satır içi: IQ belleğe bir kez yazılır, ara sonuçlar GPU'da kalır; CPU'ya TB, CRC ve UCI döner | 4.2–4.4 |
| IQ belleği | `src/gnb` düz bellek ayırır; `CudaL1` onu `cudaHostRegister` ile tanıtır. `src/radio` CUDA'yı görmez | 4.2 |
| Güç kipi | 40 W taşıyıcısında 40 W kipi (GPU 1173 MHz); NVIDIA geliştirme kiti taşıyıcısında MAXN (918 MHz), yalnız 20 MHz hedefi | 1.4, 1.6 |
| NEON | 3 dosya zorunlu, 5 dosya GPU'suz 20 MHz için; kalanı skaler | 5 |
| Çekirdek | SCTP, TUN, XFRM, nftables açık. **ESP (`esp4`) kapalı**: IMS için modül olarak derlenir; AES-GCM için `seqiv` de | 2.3, 2.4 |
| GPU'suz test | `CudaL1`'in akışı ve çekirdek gövdeleri dizüstünde g++ ile koşar; CUDA araç takımı yalnızca `nvcc` derleme denetimi için gerekir | 7.3 |
| Sığma, 20 MHz | Beklenen: sığar (en ağır yükte 8 yineleme, η ≥ 0,25 yeter). Ölçüme bağlı | 6.2 |
| Sığma, 40 MHz | **Kanıtlı değil; sonucu O-5 ölçümü belirler.** Beklenen verimde (η = 0,3) ilk iletim 8 yinelemeyle sığar; art arda iki UL slotunda 4. iletim yalnızca 5 ve 4 yinelemeyle sığar, 8 yineleme η ≥ 0,50 ister. η = 0,3 çıkarsa 40 MHz, UL slotu başına 8 CB sınırıyla açılır. Yetişmezse davranış tanımlıdır | 6.2 |

---

## 1. Donanım

### 1.1 Modül

| Özellik | Değer | Kaynak |
|---|---|---|
| CPU | 8 × Cortex-A78AE; 2 MB L2 + 4 MB L3 (toplam) | [NX-DS] |
| Çekirdek başına önbellek | L1I 64 KB, L1D 64 KB, L2 256 KB; küme başına L3 2 MB | [AGX-TB] (aynı aile); 8 · 256 KB = 2 MB, 2 · 2 MB = 4 MB ile uyumlu |
| GPU | Ampere, 1024 CUDA çekirdeği, 4 TPC, 8 SM | [NX-DS], [DG-PWR]; SM: 1024 / 128 ([AGX-TB]) |
| Bellek | 16 GB LPDDR5, 128 bit, 102,4 GB/s; CPU ve GPU ortak | [NX-DS] |
| USB | 3 × USB 3.2 Gen2, 3 × USB 2.0 | [NX-DS] |
| Ağ | 1 × GbE | [NX-DS] |
| Depolama | Harici NVMe | [NX-DS] |

[NX-DS] ilk sürüm belgesidir (2022); saat ve güç için güncel kaynak [DG-PWR]'dir (1.4).

### 1.2 CPU komut seti

| Uzantı | A78AE | Dayanak ([A78AE]) |
|---|---|---|
| Mimari | Armv8.2-A | A1.2 |
| ASIMD (NEON), 128 bit | Var | A1.2 |
| Yarım duyarlık (FP16) | Var | `ID_AA64PFR0_EL1` FP = 1, AdvSIMD = 1 (B2.87) |
| Nokta çarpım (SDOT, UDOT) | Var | `ID_AA64ISAR0_EL1` DP = 1 |
| LSE atomikleri (CAS, LDADD) | Var | `ID_AA64ISAR0_EL1` Atomic = 2 |
| AES, PMULL, SHA1, SHA2 | Seçimlik lisans; Orin'de var | `ID_AA64ISAR0_EL1` AES, SHA2; Orin Nano'da `Features: asimd aes pmull sha1 sha2` ([WOLF]) |
| SHA3, SHA512 (`EOR3` dahil) | **Yok** | `ID_AA64ISAR0_EL1` [43:32] RES0; [WOLF] |
| I8MM, BF16 | **Yok** | `ID_AA64ISAR1_EL1` [63:24] RES0 |
| Karmaşık çarpma (FCMLA) | **Yok** | `ID_AA64ISAR1_EL1` [19:4] RES0 |
| SVE | Yok | A1.2'de sayılmaz |

- Karmaşık çarpma `FMLA`/`FMLS` çiftleriyle yazılır; CRC katlaması üçlü XOR (`EOR3`) kullanamaz.
- Süreç açılışta `getauxval(AT_HWCAP)` ile ASIMD, AES ve PMULL'u denetler; eksikse durur.

### 1.3 GPU

| Özellik | Değer | Kaynak |
|---|---|---|
| Hesap yeteneği | 8.7 (`sm_87`) | [CUDA-GPU] |
| SM başına yerleşik thread / warp / blok | 1536 / 48 / 16 | [CUDA-CC] Tablo 30 |
| SM başına yazmaç | 64 K · 32 bit | [CUDA-CC] Tablo 31 |
| Shared memory | SM başına 164 KB, blok başına 163 KB; L1 ile ortak 192 KB | [CUDA-CC] Tablo 31, 32 |
| Aynı anda yerleşik çekirdek (grid) | 128 | [CUDA-CC] Tablo 30 |
| Tek duyarlık üst sınırı, 1173 MHz | 2,40 TFLOP/s | hesap: 1024 · 2 · 1,173 GHz |
| Komut üst sınırı, 1173 MHz | 1,20 · 10¹² komut/s | hesap: 1024 · 1,173 GHz |
| Programlı bağımlı başlatma (PDL) | Yok; 9.0 ve üstü ister | [CUDA-PDL] |
| MIG | Yok | [L4T-RN] 6230230 |
| Bellek tutarlılığı | Tek yönlü (I/O): GPU, CPU önbelleğindeki güncel veriyi görür. İki yönlü tutarlılık Thor ile başlar | [CUDA-TEGRA] 3.1, 3.2 |

### 1.4 Güç kipleri

[DG-PWR], Orin NX 16GB ve Orin NX 16GB Super tabloları (MHz):

| Kip (Super yapılandırması) | Çekirdek | CPU | GPU | Bellek | gStack için |
|---|---|---|---|---|---|
| MAXN_SUPER (0) | 8 | 1984 | 1173 | 3200 | Yalnızca ölçüm |
| 10 W (1), 15 W (2) | 4 | 1190,4 / 1420,8 | 612, 2 TPC | 2133 / 3200 | Kullanılmaz: 4 çekirdek |
| 25 W (3) | 8 | 1497,6 | **408** | 3200 | Kullanılmaz: GPU yetmez (6.2) |
| **40 W (4), varsayılan** | 8 | 1497,6 | **1173** | 3200 | **Karar** |

Super olmayan yapılandırmada (Orin NX 16GB sütunları) kipler MAXN (0): CPU 1984, GPU 918 MHz; 10 W (1); 15 W (2), varsayılan; 25 W (3): GPU 408 MHz.

**Güç yolu taşıyıcıya göre seçilir** (karar; `configs/host/orin-nx.yaml`'daki `power` anahtarı: `nvpmodel` kipi ve beklenen GPU saati `gpu_mhz`, `platform.md` 4.9; `rt.sh` uygular ve denetler):

| | 40 W destekleyen taşıyıcı | NVIDIA geliştirme kiti taşıyıcısı (P3768) |
|---|---|---|
| Yazma yapılandırması | Üreticinin BSP'si, `…-super` karşılığı | `jetson-orin-nano-devkit` (Super **değil**) |
| Kip | `nvpmodel -m 4` (40 W) | `nvpmodel -m 0` (MAXN) |
| GPU / CPU | 1173 / 1497,6 MHz | 918 / 1984 MHz |
| Güç sınırı | 40 W | 25 W ortalama, 30 W anlık; ortalama aşımda CPU ve GPU %50 (OC2), anlık aşımda %87,5 kısma düzeyi (OC3) |
| Kullanım | 20 ve 40 MHz | 20 MHz ve geliştirme |

- MAXN ve MAXN_SUPER güç bütçesi tanımlamaz ve deneyseldir; uzun süreli ağır yük için önerilmez ([DG-PWR]).
- 40 W kipi yalnızca `jetson-orin-nano-devkit-super` veya `-super-maxn` yapılandırmasıyla yazılmış sistemde vardır ([DG-PWR]).
- Saatler sabitlenir: seçilen kipten sonra `jetson_clocks`. Süre hedefleri 1173 MHz içindir; 918 MHz karşılıkları 6.2'dedir.
- Modül gücü sınırı aşarsa donanım saat kısar: 40 W'ta ortalama veya anlık aşımda CPU %50, GPU %75 kısma düzeyi (OC2, OC3) ([DG-PWR]). `metrics` thread'i `/sys/class/hwmon/hwmon*/oc*_event_cnt` ve INA3221 `VDD_IN` değerini izler.

### 1.5 Isı

| Eylem (CPU, GPU, SoC bölgeleri) | Sıcaklık | Kaynak |
|---|---|---|
| Yazılımla saat kısma | 99,0 °C | [DG-PWR] |
| Donanımla saat kısma | 103,0 °C | [DG-PWR] |
| Yazılımla kapatma / donanımla kapatma | 104,5 / 105,0 °C | [DG-PWR] |

Kabul sınırı: tam yükte ≤ 90 °C (karar; kısmaya 9 °C pay).

### 1.6 Taşıyıcı kart

| | NVIDIA geliştirme kiti taşıyıcısı (P3768) | 40 W destekleyen üçüncü taraf taşıyıcı |
|---|---|---|
| Orin NX modülü | Destekler | Üreticiye bağlı |
| Modül girişi | Yalnızca 5 V | 8–20 V gerekir ([NX-HV]) |
| 40 W / MAXN_SUPER | **Desteklenmez** ([CARRIER] 1) | Üretici belgesi ve BSP'si gerekir |
| Kullanılabilir en iyi GPU saati | 918 MHz (MAXN) | 1173 MHz |
| USB | 1 × USB-C (konak kipi var); 4 × Type-A, **tek hub** arkasında | Üreticiye bağlı |

- **Karar:** 40 MHz hedefi 40 W destekleyen taşıyıcı ve soğutucu ister. P3768'de hedef 20 MHz'tir; Super yapılandırması ve 40 W kipi orada kullanılmaz.
- SDR, hub arkasındaki Type-A'ya değil doğrudan modülün kök portuna bağlı konektöre takılır (P3768'de USB-C, J5). Aynı kök portta başka aygıt bulunmaz.

### 1.7 USB kesmesi

Tegra xHCI sürücüsü (`xhci-tegra.c`) kesme birleştirme aralığı atamaz; `xhci-pci.c` ve `xhci-plat.c` 40 µs atar ([L4T-SRC]). Bu yüzden:

- `platform.md` 2.6'daki d bütçesinden 40 µs'lik birleştirme adımı düşer: 144 − 40 = 104 µs (hesap).
- Kesme sayısı artar: 40 MHz'te en çok 18 paket/slot · 2000 slot/s = 36 000/s (hesap; paket başına bir kesme varsayımıyla).

---

## 2. Yazılım

### 2.1 Sürümler

| Bileşen | Sürüm | Kaynak |
|---|---|---|
| JetPack / Jetson Linux | 7.2.2 / 39.2.2 (Ekim 2026) | [L4T-RN], [JP] |
| Orin desteği | JetPack 7.2'den itibaren Thor ve Orin aynı dalda | [L4T-RN] 1 |
| Kök dosya sistemi | Ubuntu 24.04 | [L4T-RN] 1.1 |
| Çekirdek | 6.8.12 (`linux-noble`, etiket `jetson_39.2.2_GA`) | [L4T-SRC] |
| CUDA | 13.2.2 | [JP], [L4T-REPO] |
| Yerel derleyici | GCC 13.3 | [CUDA-INST] (JP7.x satırı) |
| Çekirdek için çapraz derleyici | GCC 13.2 | [L4T-RN] 1.1 |

- Kurulum: JetPack 7.2.1 ISO'su, ardından `apt update` ve `apt dist-upgrade` ([JP]). Güç kipleri yazma sırasındaki yapılandırmaya bağlıdır (1.4): 40 W taşıyıcısında üreticinin yazma yordamı izlenir. ISO, Orin Nano geliştirme kitinde Super yapılandırmasını kullanır; Orin NX için ne yaptığı yazılı değildir ([JP]). P3768 + Orin NX bu yüzden ISO ile değil, SDK Manager veya `flash.sh` ile `jetson-orin-nano-devkit` yapılandırmasıyla yazılır.
- Grafik oturum kapatılır: `systemctl set-default multi-user.target`.
- ISO kurulumu Docker'ı da kurar ([HOLO]); Docker'ın iletme kuralları `core-network.md` 6.7'deki denetime girer. gStack Docker kullanmaz.

### 2.2 Bağımlılıkların arm64 durumu

Ubuntu 24.04 arm64 deposu ([UBU]) ve üretici depoları:

| Paket | Sürüm | Not |
|---|---|---|
| `libuhd-dev`, `uhd-host` | **4.11.0.0-0ubuntu1~noble3** (Ettus PPA, arm64) | Ubuntu deposundaki 4.6.0 kullanılamaz: B206mini en az 4.9 ister (`platform.md` 1.1) |
| `cmake`, `ninja-build` | 3.28.3, 1.11.1 | |
| `libfftw3-dev` | 3.3.10 | Yalnızca `CpuL1` ve testler |
| `libfmt-dev`, `libyaml-cpp-dev` | 9.1.0, 0.8.0 | Dizüstünde 8.1.1 ve 0.7.0; kod ikisiyle de derlenmelidir |
| `libsctp-dev`, `libssl-dev`, `libsqlite3-dev` | 1.0.19, 3.0.13, 3.45.1 | |
| `libgtest-dev`, `libbenchmark-dev` | 1.14.0, 1.8.3 | |
| `clang-format-14`, `clang-tidy-14` | 14.0.6 | Dizüstüyle aynı ana sürüm |
| `rt-tests`, `stress-ng`, `trace-cmd`, `ccache`, `gcovr` | 2.5, 0.17.06, 3.2, 4.9.1, 7.0 | |
| `nftables`, `iproute2` | 1.0.9, 6.1.0 | |
| `libpcap-dev` | 1.10.4 | librohc'nin `configure` denetimi |
| Kamailio | Kaynaktan, commit `45d57b250b` (`ims.md` 6.2); paket kullanılmaz | Aşağıda |
| `libmnl-dev`, `libxml2-dev`, `bison`, `flex`, `pkgconf` | 1.0.5, 2.9.14, 3.8.2, 2.6.4, 1.8.1 | Kamailio derlemesi; `libssl-dev` ile birlikte |
| `nvidia-cuda-dev` veya `cuda-toolkit-13-2` | 13.2.2 (Jetson deposu, arm64) | `nvcc`, `cudart` |
| librohc, asn1c | Kaynaktan | Mimariden bağımsız C |

**Kamailio'nun arm64'te derlenmesi.** Eksik bir bağımlılık veya mimari engeli bulunmadı ([KAM-SRC]):
- Derleme sistemi `aarch64`'ü tanır; kilit yöntemi olarak `PTHREAD_MUTEX` seçilir (`cmake/lock_methods.cmake`). Atomik işlemlerin arm64 karşılığı yoktur, kilitli genel yol kullanılır (`atomic_ops.h` → `atomic_unknown.h`); IMS yükünde önemsizdir.
- `ims.md` 6.2'deki 28 modülün dış kitaplıkları libmnl, libxml2 ve OpenSSL'dir. `presence` ICU'ya da bağlanır; `libicu-dev`, `libxml2-dev` ile gelir.
- CMake ≥ 3.13 ister; Ubuntu 24.04'te 3.28.3 vardır. Proje kendi arm64 paketlerini de yayımlar (6.1.6, `noble`), yani kaynak bu mimaride derlenir; sabit commit'in kendisi arm64'te derlenmedi (Bölüm 10).
- Diameter kodu bizimdir (`src/core/dia/`, `ims.md` 6.5); Diameter kitaplığı gerekmez.

### 2.3 Çekirdeğin ağ desteği

Kaynak: `arch/arm64/configs/defconfig`, etiket `jetson_39.2.2_GA` ([L4T-SRC]). "Seçilir": o seçeneği açık bir seçenek `select` ile açar. "Kapalı": `defconfig`'de yok, `Kconfig` varsayılanı yok ve hiçbir seçenek onu seçmiyor.

| İhtiyaç | Seçenek | Durum |
|---|---|---|
| N2 | `IP_SCTP` | Modül (`m`) |
| N6, IMS | `TUN` | Yerleşik (`y`) |
| IPsec yönetimi | `XFRM_USER` | Yerleşik |
| IPsec ESP | **`INET_ESP` (`esp4`)** | **Kapalı** |
| AES-CBC | `CRYPTO_AES_ARM64_CE_BLK` | Yerleşik (Arm Crypto ile) |
| AES-GCM, AES-GMAC | `CRYPTO_GHASH_ARM64_CE` = `y`; `CRYPTO_GCM`; **`CRYPTO_SEQIV`** | GHASH yerleşik; GCM modül, `MAC80211` ve `CIFS` seçer. **`seqiv` kapalı**; bu iki kipin SA'ları IV'yi onunla üretir (`net/xfrm/xfrm_algo.c`, `geniv = "seqiv"`). Seçilen Kamailio sürümü bu kipleri sunmaz (`ims.md` 6.4) |
| HMAC-SHA1 / SHA256 | `CRYPTO_SHA1_ARM64_CE`, `CRYPTO_SHA2_ARM64_CE` = `y`; `CRYPTO_HMAC` | İkisi de yerleşik; HMAC'i `CRYPTO_ECHAINIV=y` → `GENIV` → `RNG_DEFAULT` → `DRBG_HMAC` zinciri seçer |
| CBC + HMAC (`authenc`) | `CRYPTO_AUTHENC`; `CRYPTO_ECHAINIV` | İkisi de yerleşik; `authenc`'i `DM_CRYPT=y` → `CRYPTO_ESSIV` zinciri seçer |
| nftables | `NF_TABLES`; `NF_TABLES_INET`; IPv4 | Modül; açık; `NF_TABLES_INET` seçer |
| NAT | `NFT_MASQ`, `NFT_NAT`, `NF_CONNTRACK` | Modül |
| nft `ct` ifadesi | **`NFT_CT`** | **Kapalı** |
| nft `reject`, `limit`, `log` | `NFT_REJECT`, `NFT_LIMIT`, `NFT_LOG` | Kapalı |
| iptables uyumu | `NFT_COMPAT`, `IP_NF_*` | Modül |

- **SCTP derlemesi gerekmez.** Önceki sürümler için yazılmış kılavuzlar ([SRK-KRN]) SCTP'nin kapalı olduğunu bildirir; 39.2.2'de açıktır.
- **ESP zorunludur:** `ims.md` 2.4, ESP'yi Linux XFRM ile işler. `INET_ESP=m`, gereken tüm şifreleme bileşenlerini (`AUTHENC`, `CBC`, `ECHAINIV`, `GCM`, `HMAC`, `SEQIV`, `SHA256`) kendisi seçer ([L4T-SRC] `net/xfrm/Kconfig` `XFRM_ESP`).
- `core-network.md` 6.7'nin kuralları `masquerade`, `iifname`, `oifname` ve `drop` kullanır; `ct` kullanmaz, bu yüzden `NFT_CT` olmadan çalışır. `NFT_CT` yine de aynı derlemede açılır.
- `/proc/config.gz` açıktır (`IKCONFIG_PROC=y`); aygıttaki gerçek durum tek komutla okunur (O-1).

**Gerçek zamanlı çekirdek.** Paket `6.8.12-rt-tegra-39.2.2` ([L4T-REPO]) aynı kaynak ağacından, `generic_rt_build.sh enable` ile değiştirilmiş `defconfig`'den kurulur ([DG-KRN]). Betiğin [L4T-RN]'de görünen bölümü `PREEMPT_RT`, `EXPERT`, `NAMESPACES` seçeneklerini açar, `KVM` ve `DEBUG_PREEMPT`'i kapatır; ağ seçeneği içermez. Buna göre tablodaki durum RT için de geçerlidir ve `esp4` orada da kapalıdır. Betiğin tamamı okunamadı (Bölüm 10).

### 2.4 Eksik modüllerin derlenmesi

Yalnızca eksik **üç modül** derlenir, çekirdek imajı değiştirilmez: `esp4` (`INET_ESP`), `seqiv` (`INET_ESP` açılınca seçilir) ve `nft_ct` (`NFT_CT`). Diğer bileşenler 2.3'e göre çalışan çekirdekte vardır. `NFT_CT` arm64'te `nf_tables` modülünü değiştirmez (`net/netfilter/Makefile`: `nft_ct_fast` yalnız retpoline ile). Çekirdek imajının değiştirildiği derlemelerde JetPack 7.2'de açılış hatası bildirilmiştir ([L4T-BOOT]).

Aygıtta, her çekirdek sürümü için bir kez (`<sürüm>` = `uname -r`; genel: `6.8.12-tegra`, RT: `6.8.12-rt-tegra`):

```
sudo apt install build-essential bc flex bison libssl-dev zstd git
./source_sync.sh -k -t jetson_39.2.2_GA                 # Linux_for_Tegra/source; çekirdek kernel/kernel-noble'da
cd kernel/kernel-noble
zcat /proc/config.gz > .config
./scripts/config --file .config --module INET_ESP --module NFT_CT
make olddefconfig
make LOCALVERSION=<sürümün 6.8.12'den sonraki kısmı> -j8 modules
sudo install -D -m644 net/ipv4/esp4.ko crypto/seqiv.ko net/netfilter/nft_ct.ko -t /lib/modules/<sürüm>/updates/gstack/
sudo depmod -a && sudo modprobe -a esp4 seqiv nft_ct
```

- `modprobe esp4`'ün başarılı olması yetmez: `seqiv`, `authenc`, `gcm` simge bağımlılığı değildir, SA kurulurken adla aranır; eksikse `ip xfrm state add` "bulunamadı" hatası verir. `net.sh check` bu yüzden `ims.md` 2.4'teki her algoritma çifti için bir deneme SA'sı kurup siler (bugünkü birleşim `hmac(sha1)` + `cipher_null`; ayrıca `cbc(aes)` ve `rfc4106(gcm(aes))`).
- Sürüm dizgesi tutmazsa modül yüklenmez. O durumda [DG-KRN] yordamı uygulanır: çekirdek ve NVIDIA modülleri birlikte derlenir, `extlinux.conf`'ta ayrı `LABEL` ile kurulur; özgün çekirdek yedek girdi olarak kalır.
- `nvidia-l4t-kernel` güncellemesinden sonra adım yinelenir. `net.sh check` üç modülün çalışan sürümde bulunduğunu da denetler.

### 2.5 Gerçek zamanlı çekirdek

| | Genel çekirdek | RT çekirdek |
|---|---|---|
| Önleme | `PREEMPT=y` ([L4T-SRC]) | `PREEMPT_RT` |
| Zamanlayıcı | `HZ_250` (`Kconfig.hz` varsayılanı) | aynı (varsayım) |
| `NO_HZ_FULL`, `RCU_NOCB_CPU` | Kapalı: `nohz_full=` ve `rcu_nocbs=` etkisizdir | [DG-RT] ayar adımları bunların açılarak yeniden derlenmesini ister; paket kapalı kabul edilir |
| GPU sürücüsü | Var | Ayrı paket: `nvidia-l4t-rt-kernel-nvgpu` |
| Durum | Üretim sürümü | **Developer Preview** ([DG-RT]) |

Kurulum ([DG-RT]): `https://repo.download.nvidia.com/jetson/rt-kernel r39.2 main` deposu ve `nvidia-l4t-rt-kernel`, `-headers`, `-oot-modules`, `nvidia-l4t-display-rt-kernel`, `nvidia-l4t-rt-kernel-nvgpu`. Çekirdek `extlinux.conf`'taki `DEFAULT primary | real-time` ile seçilir.

- **Karar:** genel çekirdek + CPU yalıtımı ile başlanır. `platform.md` 2.7 ölçütü (en çok 150 µs, p99,9 ≤ 37 µs) tutmazsa RT paketine geçilir ve O-1…O-6 onun üzerinde yinelenir.
- RT çekirdek NVIDIA paketinden kurulur, kaynaktan derlenmez: kendisi derlenen RT çekirdekte CUDA'nın 801 hatası verdiği bildirilmiştir ([RT-801]).
- Kaynaktan derlenen çekirdeklerde TPM tabanlı `hwrng`, yüzlerce µs gecikme yaratabilir; 39.2.2 `defconfig`'inde `HW_RANDOM_TPM` kapalıdır ([L4T-RN] 5748062, [L4T-SRC]).

### 2.6 Sistem ayarları

`platform.md` 2.8'in karşılığı; uygulayan yine `rt.sh`'tir, değerler `configs/host/orin-nx.yaml`'dandır.

| Ayar | Değer |
|---|---|
| Önyükleme (`/boot/extlinux/extlinux.conf`, `APPEND`; GRUB yok) | `isolcpus=managed_irq,domain,2-7 irqaffinity=0-1` |
| Güç kipi ve saatler | 1.4'teki yol: 40 W taşıyıcısında `nvpmodel -m 4`, P3768'de `nvpmodel -m 0`; ardından `jetson_clocks` |
| `cpuN/power/pm_qos_resume_latency_us`, N = 2–7 | `1` |
| xHCI kesmesi | CPU 2 |
| GPU kesmeleri (`nvgpu`) ve diğer tüm kesmeler | CPU 0–1 |
| `RLIMIT_RTPRIO`, `RLIMIT_MEMLOCK` | 99, ≥ 2 GB |
| `kernel.sched_rt_runtime_us` | 950000, dokunulmaz |
| `gstack-gnb.service` ortamı | `CUDA_DEVICE_MAX_CONNECTIONS=32`, `CUDA_MODULE_LOADING=EAGER`, `CUDA_MODULE_DATA_LOADING=EAGER` (4.6) |

---

## 3. Hangi iş nerede

### 3.1 Yerleşim

| İş | Yer | Gerekçe |
|---|---|---|
| FFT, IFFT, faz telafisi, CP | GPU | Karar; satır içi hattın ilk ve son adımı |
| PRACH korelasyonu ve algılama | GPU | 22–64 kök birbirinden bağımsız |
| PUCCH F0/F1/F2, kısa blok ve Polar çözme | GPU | 3.2 |
| DMRS kestirimi, eşitleme, demodülasyon, ters karıştırma | GPU | |
| Ters rate matching, HARQ birleştirme | GPU | Yumuşak tampon GPU belleğinde kalır |
| LDPC çözme, CB ve TB CRC | GPU | 4.8 |
| TB CRC, LDPC kodlama, rate matching, karıştırma, modülasyon, RE eşleme | GPU | |
| SSB, PDCCH, CSI-RS, DMRS üretimi | GPU | 3.2 |
| HARQ kayıtları, PDU denetimi, tanımlayıcı üretimi, bildirimler | CPU (`l1-dl`, `l1-ul`) | Dallanan denetim işi; örnek veya LLR'ye dokunmaz |
| Tablo üretimi (PSS/SSS, ZC, twiddle, LDPC tabloları) | CPU, yalnızca Config'te | Slot yolunda değil |
| UHD, `sc12` ↔ `sc16` | CPU | USB sürücüsü CPU'dadır; Tegra Linux'ta aygıtın GPU belleğine doğrudan yazması (RDMA) desteklenmez ([CUDA-TEGRA] 4.7) |
| MAC, RLC, PDCP, SDAP, RRC, NGAP, GTP-U, çekirdek ağ, IMS | CPU | Karar |

Dış dayanak: NVIDIA'nın kendi L1'i PUSCH, PUCCH (F0–F3), PRACH, PDSCH, PDCCH, SSB ve CSI-RS'in tümünü GPU çekirdekleri ve CUDA çizgeleriyle işler; Reed-Muller ve Polar çözme de GPU'dadır ([AERIAL]). O tasarım 7.2 bölünmesindedir: OFDM FFT'si radyo birimindedir. Buradaki FFT/IFFT adımları bu yüzden gStack'e özgüdür. Kaynak kod kullanılmaz; yalnızca belgesi okunmuştur.

### 3.2 İstisna taraması

Kural: bir blok yalnızca GPU'da süresini kaçıracağı kaynakla veya hesapla gösterilirse CPU'da kalır. Küçük bloklar için korkulan maliyet başlatma ek yüküdür; aynı çizgenin düğümü olan blok **ayrı başlatma ödemez**.

Sınırlar `phy.md` 5.4'tendir: örnek varışından tik u + 2'ye en az 350 µs, tik u + 3'e en az 850 µs. PRACH'in kesin sınırı u + 2'dir; UCI'nin hedefi u + 2, kesin sınırı u + 3'tür. Sonuç anı örnek varışından, uyanma ve algılama dahil (hesap; 6.1 varsayımları; ilk değer yalnız kendi yolu, ikincisi `G_UC`'nin tüm düğümleri art arda):

| Aday | GPU'daki yeri | Sonuç anı (µs) | Sınır (µs) | Karar |
|---|---|---|---|---|
| PDCCH, PBCH kodlama (Polar, N ≤ 512) | PDSCH zincirine paralel düğüm | DL yolunu uzatmaz | 220 (DL) | GPU |
| PUCCH F0/F1/F2, ≤ 11 bit | Tek düğüm; 32 kaynak aynı anda | 148 / 180 | 350 hedef, 850 kesin | GPU |
| PUSCH üzerindeki UCI, ≤ 11 bit | Tek düğüm | 148 / 180 | 350 hedef, 850 kesin | GPU |
| PRACH | İki düğüm; `polar_scl`'den **önce** (4.4) | 158 / 180; uyanma 150 iken 293 | 350 kesin | GPU |
| Polar SCL, N = 512, L = 8 | En son düğüm | 281 | 350 hedef, 850 kesin | GPU |
| Polar SCL, N = 1024 | aynı | 382: hedefi 32 µs aşar, tik u + 3'te kullanılır | 850 kesin | GPU |

SCL hesabı: budama yok, (2N − 2) ardışık f/g adımı · 100 çevrim + K yaprak · 500 çevrim (varsayım), K = 33 ve 64, 1173 MHz: 101 ve 202 µs.

**Sonuç: istisna yoktur.** O-6'da Polar SCL 850 µs'yi veya LDPC'ye verdiği gecikme 6.2'deki sınırı aşarsa CPU'ya alınacak ilk blok odur: LLR'ler sonuç belleğine yazılır, `polar/`'ın skaler çözücüsü `l1-ul`'da çalışır.

### 3.3 Gidiş geliş yükü

| Olgu | Değer | Kaynak |
|---|---|---|
| Çekirdek başlatma gecikmesi, AGX Orin, 32 iş kuyruğu | 11–13 µs, kararlı | NVIDIA çalışanının ölçümü, [LAUNCH] |
| Aynı test, varsayılan 8 kuyruk | ~12 µs, arada 1 ms'ye sıçrama | [LAUNCH] |
| Her çekirdekten sonra `cudaDeviceSynchronize`, Orin NX | 9 µs'lik çekirdek için toplam 513 µs | kullanıcı ölçümü, [NX-SYNC] |
| **Çizge** başlatma (`cudaGraphLaunch`, CPU süresi), AGX Orin, ~700 düğüm | ≈ 20 µs | kullanıcı ölçümü, [GRAPH-ORIN]; NVIDIA'nın Jetson için referans değeri yok (aynı konu) |
| Çizge başlatma, RTX 3060 (Ampere) | CPU 2,5 µs; 10 boş düğüm uçtan uca 9 µs | [GRAPH-CT] |
| Bağımlı ardışık çekirdekler arası | 1–2,9 µs (A100) | kullanıcı ölçümü, [DEP] |
| LDPC, 10 CB (K = 8448), tam çizge, 8 yineleme, DGX Spark; Sionna-RK | 279 µs; tek CB ≈ 110 µs | [SRK-LDPC] |
| LDPC, tek CB (K = 8440, R = 0,88), 8 yineleme, AGX Orin; Sionna-RK v1.2.1, ek yük dahil | ≈ 0,43 ms (şekilden okundu) | [DECODEX] Şekil 5 |

Çıkan kurallar:
1. Slot başına başlatma sayısı en çok 1 (DL) ve 3'tür (UL). Blok başına ayrı başlatma ve CPU'ya ara dönüş yoktur: 10 blok · 13 µs = 130 µs (hesap).
2. LDPC yineleme döngüsü çekirdeğin **içindedir**. Yineleme veya katman başına çekirdek başlatılmaz.
3. Yalnız LDPC'yi GPU'ya veren (look-aside) düzen seçilmez: LLR'yi CPU'da üretip geri taşımak hem ön ucu CPU'da bırakır hem iki yönlü eşitleme ekler.

---

## 4. `CudaL1`

### 4.1 Yapı

`CudaL1`, `phy.md` 6.5'teki `L1` sınıfını gerçekler ve `CpuL1`'in yerine geçer; `make_l1("cuda", L1Options)` kurar. Bellek `open`'da `L1Options` üst sınırlarına göre ayrılır; aşan `Config` reddedilir. `dl_budget_us()` 220 döndürür (4.10; yedek 1'de 280, 4.6). GPU tasarımının tek gerçeklemesidir: `phy.md` 4.1'deki `LdpcDecoder` arayüzünü kullanmaz ve ona CUDA arka ucu vermez. L2, `src/gnb` ve `src/radio` hangi L1'in çalıştığını görmez.

```
 radio-rx ── sc16 ──> rx_samples                         tx_samples ──> radio-tx
              rx_chunk │   ║ GPU okur           GPU yazar ║               ▲ tx_slot
                       ▼   ▼                              ║               │
 phy_ul ──────────> l1-ul ─ başlat ─> G_UF ─┬─> G_LD      ║               │
 ind_ul, ind_rx <──── │ <── crc_done ───────│─────┘       ║               │
                      │ <── pucch, pusch, prach, scl ── G_UC              │
 phy_dl ──────────> l1-dl ─ başlat ─> G_DL ═══════════════╝               │
 ind_dl <──────────── │ <── dl_done ──────┘ ───────────────────────────────┘
```

| Thread | Tuttuğu halka uçları | İş |
|---|---|---|
| `l1-dl` | `phy_ctl`, `phy_dl` (okur); `ind_dl`, `tx_slot` (yazar) | Durum makinesi; PDU denetimi; DL tanımlayıcısı; `G_DL` başlatma; tamamlanma |
| `l1-ul` | `phy_ul`, `rx_chunk` (okur); `ind_rx`, `ind_ul` (yazar) | Geç istek denetimi; HARQ kayıtları ve `tb_ul`; UL tanımlayıcısı; `G_UF`, `G_UC`, `G_LD` başlatma; tamamlanma; süre sınırı ve iptal |

`l1-rx` ve `l1-worker` `CudaL1`'de yoktur. Config, Start ve Stop zinciri `l1-dl` → `l1-ul` → `l1-dl`'dir; ara halkalar `CudaL1`'in içindedir.

### 4.2 Bellek

| Veri | Yer | Yazan → okuyan | Not |
|---|---|---|---|
| `rx_samples`, `tx_samples` | `src/gnb`'nin ayırdığı konak belleği, `cudaHostRegister` ile tanıtılmış | CPU → GPU; GPU → CPU | Kopya yok |
| `tb_ul`, `tb_dl` blokları | Aynı | GPU → CPU; CPU → GPU | Kopya yok |
| Tanımlayıcılar, posta kutuları, iptal ve sınır sözcükleri | `cudaHostAlloc`, `CudaL1` içinde | CPU ↔ GPU | Küçük |
| Izgara, kanal, LLR, yumuşak tamponlar, tablolar | `cudaMalloc` | GPU → GPU | CPU hiç görmez |

**Neden kayıtlı konak belleği:**
- Orin'de kayıtlı ve sabitlenmiş (pinned) bellek CPU'da önbelleklidir, GPU'da önbelleklenmez; `cudaHostRegister` I/O tutarlı platformlarda (hesap yeteneği ≥ 7.2) desteklenir ([CUDA-TEGRA] Tablo 1, 3.1, 4.1).
- IQ ve TB'ye GPU bir kez, ardışık erişir; [CUDA-TEGRA] 4.1 bu desende sabitlenmiş belleğin yeterli olduğunu söyler. Yinelemeli erişilen her şey `cudaMalloc`'tadır ve GPU önbelleğinden yararlanır.
- Unified memory seçilmedi: Orin'de tutarlılığı sürücü yazılımla sağlar, her başlatma ve eşitlemede ek işlem yapar ve bu işlem belirlenimci değildir ([CUDA-TEGRA] 4.1).
- `cudaHostAllocWriteCombined` kullanılmaz: CPU bu bölgeleri okur.

**Radyoya CUDA bağımlılığı girmeden ayırma** (`phy.md` 6.5 "Açılış sırası", `platform.md` 4.1):

1. `src/gnb` dört bölgeyi `MappedRegion` ile ayırır: `rx_samples`, `tx_samples`, `tb_dl`, `tb_ul`. Sayfa boyu makine planındaki `page_size`'tır.
2. `radio-rx` ve `radio-tx` yalnızca `std::span<cs16>` alır; `src/radio` belleğin nereden geldiğini bilmez.
3. Aynı bölgeler `L1Ports` ile L1'e verilir; havuzların aralığı `BufferPool::memory()`'dir. `CudaL1::open` dördünü `cudaHostRegister` ile tanıtır ve aygıt adresini `cudaHostGetDevicePointer` ile alır. Tanıtım başarısızsa `open` hata döner.
4. `close()` süren çizgeleri bekler, sonra `cudaHostUnregister` çağırır. CUDA türü veya başlığı `src/phy/cuda/` dışına çıkmaz.

- 2 MB sayfaların (`MAP_HUGETLB`) kaydedilebildiği belgede yazmaz; O-1'de denenir. Kaydedilemezse `orin-nx.yaml`'da `page_size: 4k`.
- GPU'nun yazdığı TB verisi ile CPU'nun yazdığı blok başlığı (başvuru sayacı) aynı 64 baytlık satırda bulunmaz.
- Çalışma anında `cudaMalloc`, `cudaHostAlloc`, `cudaHostRegister`, `cudaMemset` ve NULL stream kullanılmaz: farklı stream'lerdeki işler arasına girerlerse eşzamanlı çalışmayı engellerler ([CUDA-PG] "Implicit Synchronization").

### 4.3 DL çizgesi (`G_DL`)

| Düğüm | Bağlı olduğu | İş | Paralellik (blok / thread) |
|---|---|---|---|
| `grid_clear` | — | Slot ızgarasını sıfırlar | sembol / RE |
| `ctrl_encode` | — | PBCH ve DCI: CRC24C, Polar kodlama, rate matching, karıştırma | kod sözcüğü / bit sözcüğü |
| `tb_crc_seg` | — | TB CRC, bölütleme, CB CRC; TB'yi `tb_dl` blokundan okur | CB / 32 bitlik sözcük |
| `ldpc_encode` | `tb_crc_seg` | Bit paketli kodlama, `phy.md` 4.1 yöntemi | CB / Z_c sözcüğü |
| `ctrl_map` | **`grid_clear`**, `ctrl_encode` | PSS, SSS, PBCH, PDCCH, DMRS'leri, CSI-RS, TRS | kanal / RE |
| `rm_mod_map` | **`grid_clear`**, `ldpc_encode` | Bit seçimi, serpiştirme, karıştırma, modülasyon, güç, RE eşleme, PDSCH DMRS'i | CB / RE |
| `ofdm_mod` | `ctrl_map`, `rm_mod_map` | Faz telafisi, IFFT, CP, kırpma sayacı, `cs16`; `tx_samples`'a yazar | sembol / örnek |
| `dl_done` | `ofdm_mod` | Posta kutusu | 1 / 1 |

- `grid_clear` ızgaraya yazan her düğümden önce biter. Kenar yoksa sıfırlama, yazılmış RE'leri silebilir; konak denemesinde iki başlatma sırasından birinde yazılan verinin tümü kayboldu (ölçüm A.6).
- `rm_mod_map` tek çekirdektir: ara kodlanmış bit tamponu belleğe yazılmaz.
- En uzun yol 5 düğümdür. SSB ve PDCCH PDSCH'e paralel kalır.
- Mesajı gelmeyen slotta aynı çizge, yalnızca saklanan SSB ve CSI-RS tanımlayıcılarıyla başlatılır (`phy.md` 6.4).

**Ortak bellek taraması** (bütün çizgeler; aralarında yol olmayan iki düğüm aynı belleğe erişiyor ve en az biri yazıyorsa ya kenar vardır ya da erişilen adresler ayrıktır):

| Bellek | Yazan düğümler | Neden güvenli |
|---|---|---|
| DL ızgarası | `grid_clear`; `ctrl_map`, `rm_mod_map` | Kenar; son ikisi ayrık RE'lere yazar. Ayrıklığı L2 sağlar, L1 denetlemez (`phy.md` 6.3) |
| `tx_samples` | `ofdm_mod` | Tek yazan; örnek başına bir slot |
| UL ızgarası, kanal, LLR | `rx_ofdm`; `pusch_chest`; `pusch_eq_demod` | Zincir; her biri tek yazan |
| Yumuşak tampon | `rate_recover` (slot u) yazarken süren `G_LD` (önceki UL slotu) okur | Aynı HARQ süreci iki işte birden olamaz (`phy.md` 6.1: çözülürken gelen yeniden iletim `InvalidPdu`); `new_data` yeni tampon alır |
| `tb_ul` bloku | `tb_finish` | Blok bir kayda aittir; CB aralıkları bayt sınırında ayrıktır |
| Sonuç yapıları | Her posta kutusunun düğümü | Tür başına ayrı yapı (4.13) |
| `UlControl` | `l1-ul` yazar, `ldpc_dec` okur | Tek atomik sözcük (4.7) |

Bu tablo `graph_spec.cpp`'de veridir: her düğüm **okuduğu ve yazdığı** bellek adlarını bildirir. `GraphSpec` kurulurken, aralarında yol olmayan ve ortak belleğe erişen her düğüm çifti denetlenir; ikisinden en az biri yazıyorsa ve çift "ayrık" işaretli değilse hata verilir. Yazma-yazma kadar okuma-yazma ve yazma-okuma çiftleri de sayılır: `ctrl_encode` → `ctrl_map` kenarı eksik olsa ikisi aynı belleğe yazmaz, `ctrl_map` yarım kod sözcüğü okur. Denetim bir örneğin UL çizgelerini, aralarındaki stream ve olay kenarlarıyla tek çizge sayar; ardışık iki örneği de birlikte tarar. Bu tasarımda işaretli iki çift vardır: `ctrl_map` ile `rm_mod_map` (ızgara), `ldpc_dec` ile sonraki örneğin `rate_recover`'ı (yumuşak tampon) (A.6).

### 4.4 UL çizgeleri

Üç çizge vardır. LDPC yalnızca PUSCH ön ucunu bekler; UCI, PRACH ve Polar SCL bitmeden başlar.

| Çizge | Stream | Başlama koşulu | Düğümler |
|---|---|---|---|
| `G_UF`, PUSCH ön ucu | `hi_ul` | — | `rx_ofdm` → `pusch_chest` → `pusch_eq_demod` → `rate_recover` |
| `G_UC`, UCI ve PRACH | `hi_ul` | Aynı stream: `G_UF` bitince | `pucch` → `pucch_done`; `uci_decode` → `pusch_done`; `prach_corr` → `prach_detect` → `prach_done`; bu üç posta kutusundan sonra `polar_scl` → `scl_done` |
| `G_LD`, çözme | `lo_ldpc` | `G_UF`'nin bitiş olayı (`cudaStreamWaitEvent`) | `ldpc_dec` dalgaları → `tb_finish` → `crc_done` |

| Düğüm | İş |
|---|---|
| `rx_ofdm` | `rx_samples`'tan `cs16` okur; CP atma, FFT, faz telafisi, ızgara |
| `pusch_chest` | LS, τ, CFO, süzme, gürültü, DTX kararı |
| `pusch_eq_demod` | Eşitleme, max-log LLR (`int8`), ters karıştırma, UCI RE'lerinin ayrılması |
| `rate_recover` | Ters serpiştirme, ters rate matching, yumuşak tampona doymalı toplama veya ilk iletimde üzerine yazma. Bir konuma düşen LLR'ler gönderim sırasıyla (e_k, k artan) tek tek eklenir ve her toplamada [−128, 127]'ye doyurulur; ilk iletimde başlangıç 0'dır, alınmayan ve dolgu konumları 0 kalır. CPU ile aynı kuraldır (`phy.md` 4.1) |
| `pucch` | 32 kaynağa kadar F0, F1, F2; ≤ 11 bitte sonuç, ≥ 12 bitte LLR |
| `uci_decode` | PUSCH üzerindeki HARQ-ACK, CSI (≤ 11 bit); PUSCH'un ölçüm sonuçları |
| `prach_corr`, `prach_detect` | `rx_samples`'tan PRACH penceresi FFT'si, kök çarpımı, 512 noktalı IDFT, güç profili, eşik |
| `polar_scl` | ≥ 12 bitlik tüm UCI (PUCCH F2 ve PUSCH) |
| `ldpc_dec` | 4.8 |
| `tb_finish` | Çözülen CB'lerin bitlerini `tb_ul` blokuna yazma, TB CRC, `TbResult` |

- `polar_scl` en sondadır: uzun sürse de PRACH'in kesin sınırını (350 µs) ve kısa UCI'yi geciktirmez. İlgili parçanın `UciEntry`'si `scl_done` gelince yazılır.
- **CPU ara karar vermez.** DTX'i `pusch_chest` bulur ve GPU'daki PUSCH durumuna yazar; `rate_recover` bu durumda yumuşak tampona dokunmaz, `ldpc_dec` ve `tb_finish` o TB'yi atlar.
- HARQ kaydı başlatmadan önce **geçici** açılır: `l1-ul` yumuşak tampon ve `tb_ul` blokunu ayırır, tanımlayıcıya "üzerine yaz" veya "ekle" işaretini koyar. `pusch_done`'daki durum DTX ise kayıt `phy.md` 6.1 tablosuna göre kapatılır veya eski haline döner. `new_data` ile yenilenen sürecin eski tamponu ancak eski çözmenin `crc_done`'ı görülünce bırakılır.
- FFT slot başına bir kez, son örnek geldikten sonra başlatılır. Sembol başına başlatma seçilmedi: 14 · 20 µs = 280 µs başlatma, buna karşı kazanılacak FFT süresi ~10 µs (hesap).
- S slotunda `G_UF`'nin yalnızca `rx_ofdm`'i iş yapar; `G_LD` başlatılmaz.

### 4.5 Çizge kuralları

| # | Kural | Dayanak |
|---|---|---|
| 1 | Çizgeler Config'te kurulur; slotta yalnızca `cudaGraphLaunch` çağrılır | Kurulum maliyeti bir kez ödenir ([CUDA-GR]) |
| 2 | Her çizgeden 4 örnek vardır; **boş olan** seçilir (4.13) | Aynı `cudaGraphExec_t` kendisiyle eşzamanlı çalışamaz ([CUDA-GR]) |
| 3 | Düğüm parametresi sabittir: o örneğin tanımlayıcı bloğunun adresi. Slot içeriği tanımlayıcıya yazılır | `cudaGraphExecKernelNodeSetParams` çağrısı kalkar |
| 4 | Grid ve shared boyu düğüm başına sabittir; işi olmayan blok ilk fazda çıkar | Topoloji ve grid değişmez |
| 5 | `G_LD`'nin hafif ve ağır dalga sayısına (a, b) göre **ayrı kurulmuş 8 türü** vardır. `l1-ul`, şu sırada yükü kapsayan **ilk** türü seçer: (0,1), (1,0), (0,2), (1,1), (2,0), (0,3), (1,2), (0,4). h ağır, l hafif CB'yi (a, b) kapsar, eğer h ≤ 8b ve h + l ≤ 16a + 8b ise: **hafif CB ağır dalganın boş yerine de konur** (4.13). Sıra en kötü süreye göredir (hafif dalga 2 · 202, ağır dalga 316 kenar); h + l ≤ 32 olan 560 bileşimin hepsinde seçilen tür, kapsayanların en kısasıdır. Taşma olmasa 240 bileşim hiçbir türe sığmazdı (hesap, A.4) | İki dalga türünün grid ve shared boyu farklıdır (4.8). `cudaGraphNodeSetEnabled` ve `…SetParams` slotta çağrılmaz: güncellenen çizge, sonraki başlatmada yükleme maliyetinin bir bölümünü yeniden öder ([GRAPH-CT]) |
| 6 | Koşullu (`WHILE`/`IF`) düğüm kullanılmaz; erken durdurma çekirdeğin içindedir | Döngü başına ek düğüm maliyeti yoktur |
| 7 | Çekirdekler `-arch=sm_87` ile önceden derlenir; JIT yoktur | [CUDA-TEGRA] 4.7 JIT'i belirlenimci uygulamalar için önermez |
| 8 | cuFFT kullanılmaz; FFT çekirdeği bizimdir (768, 1024, 1536, 2048, 512) | cuFFT çekirdeklerinin çoğu PTX'tir ve plan kurulurken JIT ile derlenir ([CUFFT]); FFT, `cs16` dönüşümü ve faz telafisiyle tek çekirdekte birleşir |
| 9 | Start'tan önce her çizge örneği en az 100 kez boş tanımlayıcıyla çalıştırılır | İlk başlatma çizgeyi GPU'ya yükler ([GRAPH-CT]); bu maliyet slot yoluna kalmaz |

### 4.6 DL ve UL'nin tek GPU'yu paylaşması

Kaynakların söylediği:
- Stream önceliği yalnızca bekleyen işler arasında tercih bildirir; **çalışan çekirdeği kesmez** ve sıra garanti etmez ([CUDA-PG] "Stream Priorities").
- Farklı stream'lerin çekirdekleri, SM'de yer varsa aynı anda çalışabilir; bu da garanti değildir ([CUDA-GC]).
- Shared/L1 bölüşümü değişen çekirdekler birbirini bekletebilir ([CUDA-PG] "Implicit Synchronization").
- Ayrı stream'ler aynı iş kuyruğuna düşerse sahte bağımlılık oluşur; kuyruk sayısı `CUDA_DEVICE_MAX_CONNECTIONS` ile 32'ye çıkar ([CUDA-ENV]).

**Karar: yan yana çalışma.** LDPC, SM'lerin bir bölümünü sürekli boş bırakır. DL ve ön uç bloklarının beklemeden oraya yerleştiği **doğrulanamadı**: kaynaklar bunu olanaklı sayar, garanti etmez. O-4 ölçer; tutmazsa aşağıdaki yedeklerden biri kullanılır.

| Kural | Değer | Neden |
|---|---|---|
| Stream | `hi_dl`, `hi_ul` en yüksek öncelik; `lo_ldpc` en düşük | Bekleyen işler arasında DL ve ön uç öne geçer |
| LDPC grid'i | Bir `ldpc_dec` düğümünün tüm blokları aynı anda yerleşir: hafif türde (≤ 27 etkin satır) SM başına 2 CB, ağır türde 1 CB | Bekleyen LDPC bloğu kalmaz, kuyruk başı DL'ye açılır |
| LDPC'nin SM payı | Shared ≤ 147 KB (hafif 2 · 74 880, ağır 109 056 bayt), thread ≤ 192, yazmaç ≤ 24 K (thread başına ≤ 128) | SM başına ≥ 17 KB shared, 1344 thread, 40 K yazmaç boş kalır |
| DL ve ön uç blokları | Shared ≤ 16 KB, thread ≤ 256, thread başına ≤ 64 yazmaç | Boş paya sığar (hesap: 256 · 64 = 16 K yazmaç) |
| Shared/L1 bölüşümü | Tüm çekirdeklerde `cudaSharedmemCarveoutMaxShared` | Bölüşüm değişmez |

Yan yana çalışmanın gerçekleşmediği O-4'te görülürse iki yedekten biri kullanılır; O-5'in ölçümüyle daha çok yineleme bırakan seçilir (hesap; paketli gövde, η = 0,3 / 0,5; t_son ve T8 6.2'deki gibi):

| | Yedek 1: `ldpc_dec` tek yinelemelik parçalara bölünür | Yedek 2: SM'ler green context ile 4 + 4 bölünür |
|---|---|---|
| Nasıl | Durum parçalar arasında GPU belleğinde saklanır: ağır dalga başına 2 · 8 · 109 KB, 34 µs. **Hafif dalga kullanılmaz**, yalnızca (0, b) türleri başlatılır. t_son'da t_yin yerine parça süresi alınır | 8.7'de en küçük bölüm 4 SM'dir ([CUDA-CC] Tablo 30) |
| DL'nin en uzun beklemesi | T8 / 8 + 10 + 34: 127 µs (46 satır), 104 (37), 86 (27) | 0 (kendi SM'leri) |
| `G_DL` ölçütü (O-4) | ≤ 183 µs; `dl_budget_us()` = 280, teslim sınırı T(n) − 550 µs (`phy.md` 6.4). Hesap: 50 + 127 = 177 µs, DL yolu 97 + 177 = 274 µs. T8 ≤ 711 µs iken tutar | ≤ 123 µs; `dl_budget_us()` = 220 |
| 40 MHz, 46 satır, iki slotun yinelemesi | η = 0,3: 4 ve çözülmez; 0,5: 4 ve 4 | η = 0,3: ikisi de çözülmez; 0,5: 5 ve çözülmez |
| 20 MHz, 46 satır, iki slotun yinelemesi | η = 0,3: 6 ve 6; 0,5: 8 ve 8 | η = 0,3: 5 ve 4; 0,5: 8 ve 8 |

Yedek 1'de hafif dalganın yasak olmasının nedeni (hesap, η = 0,3): SM'yi paylaşan 27 satırlık 14 CB'nin tek yinelemelik parçası 157 µs sürer (2 · 53 + 10 + 41); `G_DL` 207 µs'ye, DL yolu 304 µs'ye çıkar ve 280'i aşar. Aynı CB'ler iki ağır dalgada toplamda aynı sürede çözülür.

MPS kullanılmaz: GPU'yu tek süreç kullanır.

### 4.7 Gönderme, tamamlanma, süre ve iptal

**Posta kutusu.** Her sonuç türünün örnek başına bir posta kutusu vardır:

```cpp
struct alignas(64) Mailbox { uint32_t seq; uint32_t status; };   // seq: mutlak slot numarasının alt 32 biti
```

- Yazan düğüm, bağlı olduğu tüm düğümler bittikten sonra çalışır ve `seq`'i sistem kapsamlı `release` ile yazar (`cuda::atomic_ref`, `cuda::thread_scope_system`). Sistem kapsamlı atomikler hesap yeteneği ≥ 7.2'de desteklenir ([CUDA-TEGRA] 4.7).
- CPU `seq`'i `acquire` ile okur; beklenen değeri görünce sonuç yapısı ve TB blokları tamdır. `phy.md` 6.5'teki görünürlük kuralı böyle sağlanır.

**Kesmesiz öğrenme.** `cudaStreamSynchronize`, `cudaEventSynchronize` ve `cudaLaunchHostFunc` kullanılmaz: ilk ikisi thread'i sürücüde bekletir, üçüncüsü sonucu sürücünün thread'inden verir. Bunun yerine:
1. Başlatma anında beklenen bitiş hesaplanır: çizge türü ve yük sınıfı başına kayan ortalama.
2. Thread `Notifier::wait_until(beklenen − 10 µs)` ile uyur; yeni mesaj gelirse uyanır ve onu işler.
3. Sonra `seq`'i 5 µs'lik `cpu_relax()` turları ve 20 µs'lik `wait_until` aralarıyla okur. Algılama gecikmesi ≤ 20 µs (hedef).

GPU kesmesi RT CPU'lara düşmez.

**Gönderme.** UL slotu başına sıra: boş örnek al → tanımlayıcıyı yaz → `cudaGraphLaunch(G_UF, hi_ul)` → `cudaEventRecord(hi_ul)` → `cudaGraphLaunch(G_UC, hi_ul)` → `cudaStreamWaitEvent(lo_ldpc)` → `cudaGraphLaunch(G_LD, lo_ldpc)`. LDPC'nin satır kümesi (`received_rows()`, 4.8) ve dalga türü PDU'lardan ve HARQ kaydından bilinir, yineleme sınırını ortak plan verir (aşağıda); GPU sonucu beklenmez. Çözülecek CB yoksa `G_LD` başlatılmaz.

**`pusch_due`:**

| Adım | Kural |
|---|---|
| Süre sınırı | t_son = T(`pusch_due`) − (215 + t_yin) µs, iş başına. Hesap: `l1-ul`'un uyanması 150 (`platform.md` 2.7'nin en büyüğü; `phy.md` 5.4 ile aynı) + süren yineleme t_yin + kalan düğümler 15 + algılama 20 + bildirim 30 |
| Süren yineleme t_yin | İşin en uzun dalgasında tek yineleme. Hesap (paketli gövde, η = 0,3): 46 satırda 83 µs; hafif dalgada 27 satırla 106 µs, çünkü SM'yi iki CB paylaşır. t_son buna göre pusch_due'dan 298 veya 321 µs öncedir. Çalışırken aşağıdaki süre modelinden gelir |
| Yineleme sınırı | İş başına 4 … `ldpc_max_iterations` (8). Bilinen bütün bekleyen UL işleri için **birlikte** seçilir (aşağıda, "Ortak yineleme planı"). Son değeri 8'in altında kalan işte `ldpc_iter_capped` artar |
| Süre modeli | Bir dalganın yineleme süresi, içindeki en ağır CB'ninkidir: t = `core` + `per_row`·(n − 4) + `per_edge`·(E − E_K), (n, E) = `count_rows(active_rows)` (`phy.md` 4.1, 5.4). Katsayılar Start'ta GPU'da ölçülür (`GpuRuntime::calibrate`, 4.12): iki BG, Z_c = 384; ağır ızgarada `phy.md` 5.4'ün K, H, A kümeleri, hafif ızgarada SM başına 2 CB ile K, H ve {0–3, 13–35}. Küçük Z_c için aynı değer üst sınırdır: thread sayısı azalır, thread başına iş değişmez. Çalışırken ölçülen oranla düzeltilir (`ldpc_cycle_ratio{gpu}`) |
| Sığmayan TB | Planın kabul etmediği TB çözülmez; `rate_recover` yine çalışır. `Present`, `tb_ok = false`, `deadline_hit = true` |
| Gerçekleşen gecikme | t_son'da `crc_done` gelmemişse `l1-ul` iptal bitlerini **`Deadline` nedeniyle** koyar; bitmiş CB'ler korunur, TB `deadline_hit` ile bildirilir |

**Ortak yineleme planı.** `lo_ldpc` işleri sırayla çalıştırır: öndeki işin her yinelemesi arkadakinin süresinden gider. Her işi yalnız kendi t_son'una göre sınırlayan kural ikinci slotu düşürür: iki slotta 4. iletim ve T8 = 664 µs'de slot 8 6 yineleme alır, slot 9 en az yinelemeyle (4) bile, kendi örnek varışından 1643 µs sonra biter ve t_son'unu (1552 µs) aşar (hesap, A.8). Bu yüzden `l1-ul` sınırları birlikte seçer. Kural ve kod `CpuL1` ile ortaktır: `plan_ul` ve `raise_ul` (`ldpc/ul_plan.h`, `phy.md` 4.1); GPU'ya özgü olan yalnızca süre ölçütüdür:

| Adım | Kural |
|---|---|
| İşler | `lo_ldpc` sırasıyla: bitmemiş `G_LD`, gönderilen slot u ve, UL slotuysa, u + 1. Bitmemiş işin sınırı sabittir, yalnız süresi sayılır. u + 1'in yükü isteğinden ve HARQ kayıtlarından bilinir; örneklerinin en erken anda (d = 0) geleceği varsayılır. Desenlerde ardışık UL slotu en çok ikidir (`phy.md` 1.5) |
| Tahmini bitiş | b_j = max(b_{j−1}, hazır_j) + Σ dalga (yineleme süresi · n_j + 10 µs) + o aralığa düşen `G_DL`, `G_UF` ve `G_UC` süreleri (yan yana çalışma LDPC'yi hiç yavaşlatmasa da tam sayılır). hazır_j: `G_UF`'nin bitişi. Öndeki işin `crc_done`'ı görüldüyse b_{j−1} o andır. Plan, her j için b_j ≤ t_son_j ve iş başına çözülecek CB ≤ `kMaxLdpcCb` ise **sığar** |
| 1. Ortak sınır | Bütün TB'lerle, iki slotta birlikte 8, 7, … 4 denenir; sığan ilk değer alınır |
| 2. Kabul | 4'te de sığmıyorsa TB'ler iş sırasıyla, iş içinde L2'nin öncelik sırasıyla tek tek eklenir; planı sığmaz yapan TB kabul edilmez. Sonra 1. adım kabul edilenlerle yinelenir. u + 1 için bu karar geçicidir, kendi gönderiminde yeniden verilir |
| 3. Artan pay | İşler sırayla: plan sığdıkça sınır birer artar |

- **Sonuç** (süre modeli tuttuğu sürece): bekleyen TB'lerin tümü 4 yinelemeyle birlikte sığıyorsa hiçbiri süre sınırına düşmez; en düşük sınır, olabilecek en yüksek değerdedir; artan pay öndeki işe gider. Öndeki işe verilir, çünkü arkadaki iş payını, öndeki erken bitince geri alabilir (aşağıda); tersi olmaz.
- En çok 31 sığma denetimi yapılır (`phy.md` 4.1); yük sığıyorsa 1.
- En az 4 yineleme, öncelik sırası ve çözülmüş CB'lerin korunması `phy.md` 5.4 kural 2, 4 ve 5 ile aynıdır.

**Planın yenilenmesi.** Plan her UL slotu gönderilirken kurulur (`plan_ul`). Süren iş `lo_ldpc`'de tek başına kalınca, yani öndekinin `crc_done`'ı görülünce veya u + 1 gönderilemeyince sınırı yükseltilir (`raise_ul`). Süren işin sınırı `UlControl`'dadır ve `ldpc_dec` onu her yinelemenin başında okur; daha yüksek bir sınır sığıyorsa `l1-ul` onu yazar. Süren işin sınırı düşürülmez. Arkasında gönderilmiş iş varken öndekinin `crc_done`'ı, beklenen bitişten bağımsız olarak 50 µs arayla da okunur: erken bitiş böyle en geç 70 µs içinde görülür (hesap: 50 + algılama 20). Bedeli CPU 5'te en çok %2'dir (hesap: 5 ms'de ≤ 1000 µs / 50 = 20 okuma · 5 µs, hedef).

| Durum | Davranış | Slot 8 / 9, iki 4. iletim, T8 = 664 µs (hesap) |
|---|---|---|
| İki istek de elde, erken durma yok | Olağan plan. İki slotun çözmesi üst üste biner; slot 9'un beklemesi b_j'dedir | 5 / 4 |
| u + 1'in isteği geç geldi veya hiç gelmedi | u'nun son örneği T(u + 1)'den sonra geldiğinden isteğin süresi dolmuştur (`phy.md` 6.4). `l1-ul`, u + 1'in geç istek denetimini plandan hemen önce yapar. İstek yoksa `LateRequest` yazılır, slot alınmaz, **pay ayrılmaz**; sonradan gelen istek `NotProcessed` ile kapatılır ve planı değiştirmez | 7 / — |
| u + 1'in isteği elde, slot gönderilemedi (kayıp örnek, boş örnek yok) | u + 1 plandan çıkar, süren iş yükseltilir | 5 → 7 / — |
| Öndeki işin CB'leri erken durdu, DTX çıktı veya iptal edildi | `crc_done` görülünce arkadaki iş, sürüyor olsa da yükseltilir | Slot 8 3. yinelemede biterse slot 9 4 → 6; 2.'de biterse 4 → 7 (70 µs geç görülse de) |
| `l1-ul` slot 8'de 150 µs geç uyandı | Plan gerçek andan kurulur | 4 / 4 |

- Aynı işin önceki dalgasından artan pay o iş içinde dağıtılmaz: GPU dalga bitişini bildirmez. Pay, iş bitince arkadaki işe geçer.
- Önceki periyodun işi plana kalamaz: her iş T(`pusch_due`) = T(u + 5)'ten önce biter, sonraki periyodun ilk UL örnekleri 7D1S2U'da T(u + 10), DDDSU'da T(u + 6) dolayında gelir.

**İptal ve sınır sözcüğü.** Örnek başına bir `UlControl` (4.13) vardır: 64 baytlık kendi satırında tek 32 bitlik sözcük; bit 0–7 `pusch[i]`'nin iptali, bit 8–11 işin yineleme sınırı. Sabitlenmiş bellektedir.

| Konu | Kural |
|---|---|
| Yazan | Yalnızca `l1-ul`; yeni değerin tamamını tek `store` ile, `release` sırasıyla yazar. İş sürerken iptal biti geri alınmaz, sınır düşürülmez |
| İlk değer | Örnek boş listeden alınınca, tanımlayıcı yazılırken, `G_LD` başlatılmadan önce: iptal bitleri 0, sınır plandaki değer. **Aynı anda örnek kaydındaki bütün `CancelCause`'lar `None` yapılır**; önceki işten kalan `Released`, yeni TB'yi `NotProcessed` bildirirdi. O anda okuyan yoktur: örnek ancak `crc_done` görülünce boşa çıkar (4.13) |
| Okuyan | `ldpc_dec`: her yinelemenin ilk fazında `tid 0` sözcüğü sistem kapsamlı atomikle, `acquire` sırasıyla bir kez okur; iptal biti konmuşsa veya sınır kadar yineleme yapılmışsa kararı `stop_after`'a yazar. Thread'ler sözcüğü ayrı ayrı okumaz: farklı değer görürlerse bariyerde kilitlenirler (4.12, kural 3). Sınırında durmuş blok, sınır sonradan yükselse de yeniden başlamaz |
| İptalin etkisi | Bit konmuşsa CB, çözülmemişse `cb_not_run` olur; başlamamış dalgaların blokları ilk fazda çıkar. Tamamlanma yine gelir; tampon ve TB blokları ondan önce bırakılmaz |
| **Neden** | GPU bilmez. `l1-ul`, örnek kaydında PUSCH başına `CancelCause {None, Deadline, Released}` tutar. Süre sınırı `Deadline`; `harq_release`, süreç yenileme ve Stop `Released` yazar. `Released`, `Deadline`'ın üzerine yazılır, tersi olmaz. `CrcEntry` buna göre seçilir (4.13): kesilen TB `NotProcessed` değil `deadline_hit` olur |

İptalden sonra bitiş: süren yineleme 106 + düğümler 15 + algılama 20 = 141 µs (hesap) ≤ 300 µs (`phy.md` 4.1).

### 4.8 LDPC çözücü

**Algoritma:** `phy.md` 4.1 ile aynı katmanlı ofset min-sum: satır sırası, `int8` APP, aynı doyma, aynı β, aynı mesaj sınırı, her yinelemede CB CRC ile durma. Tümü tam sayıdır; bu yüzden aynı LLR'den AVX2, skaler ve GPU yolları **aynı bitleri ve aynı yineleme sayısını** üretir. Bu, `phy.md` 8.2'deki ortak ölçütten sıkıdır ve çekirdeğin birim testi ölçütüdür.

**Gövde: 4 şeritli paketleme** (karar). Dört `int8`, bir 32 bitlik sözcükte taşınır; doymalı toplama, mutlak değer ve karşılaştırma sözcük içi işlemlerle yapılır. Dizüstü taslaklarında:

| Gövde | Thread, Z_c = 384 | Kenar mesajı başına maliyet | Shared, 46 satır | Karar |
|---|---|---|---|---|
| Tek şeritli | 384 | ≈ 47 komut (hesap: 30,8 · 1,54) | 103 KB | Yalnız Z_c, 4'ün katı değilse |
| 4 şeritli, sıkıştırılmış mesaj | 96 | **30,8 komut** | 109 KB | **Seçildi** |
| 4 şeritli, açık mesaj | 96 | 25,3 komut | 156 KB | Seçilmedi: SM'de DL'ye yer kalmaz (4.6) |

Komut = gövdenin 46 satırlık yinelemesinin tek tek sayılan 32 bitlik işlemleri: `lop3`, kaydırma, toplama, çarpma ve bellek erişimi birer komuttur; dizi adresi hesabı **dahildir** (adressiz 30,1). GPU'nun gerçek komut sayısı değildir; o, `nvcc` çıktısından ve O-5'ten öğrenilir. 1,54: iki gövdenin aynı komut setindeki oranı; aarch64'te çalıştırılan komut, kenar mesajı başına 73 ve 48'dir (ölçüm A.1).

Doğrulama (ölçüm A.1): tek şeritli gövde AVX2 taslağıyla 9 884 160 APP değerinde (yalnız BG1, Z_c = 384); 4 şeritli gövdeler skaler gövdeyle 13 118 112 değerde (BG1 ve BG2; Z_c = 12, 24, 48, 96, 192, 384) farksızdır. Yineleme sabit 8'dir; CRC ile durma ve diğer Z_c'ler henüz sınanmadı.

| Konu | Karar |
|---|---|
| Blok | Bir CB; Z_c / 4 thread. Z_c 4'ün katı değilse Z_c thread, tek şeritli gövde |
| Katman | İki faz, ikisinden sonra da bariyer. *Oku*: APP ve eski mesajı okur, farkı ve min1, min2, işaret çarpımını bulur. *Yaz*: yeni mesajı ve APP'yi yazar. Faz içinde iki thread aynı sözcüğe yazmaz |
| APP | Shared memory, `int8`, **döndürülmüş**: sütun, son kullanan satırın kaydırmasıyla saklanır; yazma her zaman sözcük hizalıdır, okuma iki sözcük + kaydırmadır. Göreli kaydırmalar satır kümesine bağlıdır, `l1-ul` TB başına hesaplar (`rel_shift`) |
| Kontrol mesajı | min1 ve min2 (şerit başına birer bayt), işaret ve min1 yeri (kenar başına birer bit) |
| **Etkin satır kümesi** | Tanımı `phy.md` 4.1'dedir: satır 0–3 ve parite sütunundan en az bir bit alınmış satırlar, iletimlerin birleşimi. `CpuL1` ile aynı işlev hesaplar: `ldpc/row_set.h`, `received_rows()`. Küme TB'nin tüm CB'leri için ortaktır ve HARQ kaydındadır. MCS 27'nin 2. iletiminde en yüksek dolu sütuna kadar çalışmaya göre 40 MHz'te 36 satır / 270 kenar yerine 27 / 202, 20 MHz'te 35 / 265 yerine 26 / 197 |
| Dalga türleri | **Hafif**: ≤ 27 satır, 74 880 bayt shared (27 satırlık her kümenin üst sınırı), grid 16 (SM başına 2). **Ağır**: 109 056 bayt, grid 8 (SM başına 1); > 27 satırlı CB'ler ve yer kaldıkça hafif CB'ler. İki ayrı düğüm türüdür; bir dalgadaki CB'lerin BG'si, Z_c'si ve satır kümesi farklı olabilir |
| Sığma | İş başına en çok 32 CB; fazlası 4.7'deki "sığmayan TB" kuralına girer |
| CB CRC | Her thread kendi bitlerinin kalan katkısını sabit tablodan toplar (x^n mod P; konum sondan sayılır, tablo K'den bağımsızdır) ve shared'deki kendi yuvasına yazar; ayrı bir fazda ağaç biçiminde XOR'lanır. Birden çok thread aynı sözcüğe atomiksiz XOR yapmaz |

Shared boyu (hesap): (min(22 + R, 68) + 23 + 2R + Σ ⌈d_i / 4⌉) · Z_c bayt; d_i satır derecesi, 23 satır içi ara sonuçlar. Tek şeritli gövdeden 4 şeritliye geçiş warp sayısını CB başına 12'den 3'e indirir; SM çevrim başına 4 warp komutu verebildiğinden (hesap: 128 / 32) ağır türde η en çok 0,75 olabilir. Komut gecikmeleri de sayılınca (hesap, A.1; ALU 2–4, shared 12–30 çevrim varsayımı) üst sınır 0,67–0,74'tür: bu modelde T8 en iyi 270–295 µs olur.

### 4.9 Diğer çekirdekler

| Çekirdek | Yöntem |
|---|---|
| FFT/IFFT | Blok başına bir sembol, shared içinde Stockham; 1536 = 3·8·8·8, 768 = 3·4·8·8, 512 = 8·8·8. `cf32` |
| Gold dizisi | Blok başlangıcına GF(2) atlama tablosuyla gidilir, sonra 32 bitlik sözcükler sırayla; `phy.md` 4.3'teki tablo |
| LLR | `cf32` → `int8`; ölçek ve doyma `CpuL1` ile aynı formül |
| TB CRC | CB kalanları x^(sonraki bit sayısı) ile çarpılıp XOR'lanır |
| Kısa blok | 32 noktalı Hadamard, 32 maske; kaynak başına bir blok |

Kayan noktalı adımların (FFT, kestirim, eşitleme, LLR) sonucu CPU ile bit bit eşit beklenmez; sınırlar 7.3'tedir. LLR'den sonrası (ters rate matching, LDPC, CRC) ve DL'de modülasyona kadarı bit bit eşittir.

### 4.10 Slot çizelgesi

40 MHz, 7D1S2U, UL slotları 8 ve 9'da 4. iletim (46 satır, 14 CB), 1173 MHz, d = 150 µs, paketli gövde ve η = 0,3, L2'nin CB sınırı kapalı; ortak plan slot 8'e 5, slot 9'a 4 yineleme verir (4.7, 6.2). Bir karakter 50 µs (hesap):

```
             T(9)      T(10)     T(11)     T(12)     T(13)     T(14)
hava        |UUU s9 UUU-- s10 ----- s11 ----- s12 ----- s13 ----- s14 ---
ran-slot    |   MM        MM        MM        MM        MM        MM
G_DL        |      DD        DD        DD        DD        DD        DD
G_UF        |    88        99
G_UC        |     88        99
G_LD        |      888888888 888888888889999999999999999
sonuç       |                             8              9
pusch_due   |                                        8         9
```

(M MAC, D DL çizgesi, 8/9 o slotun ön ucu, UCI'si veya LDPC'si. Aynı sütunda G_DL ve G_LD: yan yana çalışma, doğrulanamadı; 4.6.)

DL yolu (son mesajdan, µs; hedef): uyanma 37 + denetim ve tanımlayıcı 20 + başlatma 20 + `G_DL` 50 + algılama 20 = **147** ≤ 220 (`dl_budget_us()`). `G_DL` için kalan üst sınır 220 − 97 = 123 µs'dir.

### 4.11 Hata

| Olay | Davranış |
|---|---|
| CUDA çağrısı hata döndürdü | `CudaL1` `fatal` ile biter, systemd süreci yeniden başlatır. `CpuL1`'e çalışırken geçilmez |
| Posta kutusu beklenen süre + 5 ms'de gelmedi | Aynı |
| `G_DL` kesime yetişmedi | `radio-tx` sıfır slotu gönderir, `SlotMissed` (`phy.md` 6.4 "Kaçırma davranışı"); çizge sürer, `tx_slot` yazılmaz |
| Boş UL örneği yok | Slotun PDU'ları `NotProcessed` ile kapatılır, `gpu_instance_busy` artar |
| Boş DL örneği yok | Slot kodlanmaz, `SlotMissed` yolu |
| Bellek yetmedi | Yalnızca `open`/Config'te olabilir; süreç başlamaz veya `InvalidConfig` |

`l1-dl` ve `l1-ul`'da `cudaGraphLaunch`, `cudaEventRecord` ve `cudaStreamWaitEvent` sistem çağrısı içerebilir; [LAUNCH]'taki izlerde başlatma sırasında `ioctl` görülür. Bu üçü RT yolunda izinlidir (`platform.md` 8.2).

### 4.12 Dosyalar

```
src/phy/cuda/
  cuda_l1.h, cuda_l1.cpp        L1 gerçeklemesi, l1-dl ve l1-ul gövdeleri (CUDA başlığı yok)
  descriptors.h                 4.13'teki düz yapılar (CUDA başlığı yok)
  graph_spec.h, graph_spec.cpp  düğümler, kenarlar, okunan ve yazılan bellek, grid ve shared boyları (CUDA başlığı yok)
  runtime.h                     GpuRuntime arayüzü (CUDA başlığı yok)
  host_runtime.cpp              GPU'suz çalıştırma: test (CUDA başlığı yok)
  kernels/*.h                   çekirdek gövdeleri, faz biçiminde (CUDA başlığı yok)
                                ortak: src/phy/ldpc/row_set.h, ul_plan.h (phy.md 4.1)
  cuda_runtime.cu               GpuRuntime'ın CUDA gerçeklemesi ve __global__ sarmalayıcılar
```

```cpp
struct LdpcTime  { float core, per_row, per_edge; };            // ns, tek yineleme (4.7)
struct GraphTimes { LdpcTime heavy[2], light[2]; float dl, uf, uc; };   // [BG − 1]; G_DL, G_UF, G_UC, ns
class GpuRuntime {                                              // yalnız CudaL1 kullanır
 public:
  virtual ~GpuRuntime() = default;
  virtual bool map_host(std::span<std::byte>) noexcept = 0;     // open
  virtual DevSpan alloc(size_t bytes) noexcept = 0;             // open, Config
  virtual GraphId build(const GraphSpec&) = 0;                  // Config
  virtual GraphTimes calibrate() = 0;                           // Start; CUDA ölçer, HostRuntime testin verdiği tabloyu döndürür (7.3)
  [[nodiscard]] virtual bool launch(GraphId, Queue, GraphId after) noexcept = 0;   // DL slotunda 1, UL slotunda ≤ 3
};
```

**Çekirdek gövdesi kuralı.** Her çekirdek, bariyerlerle ayrılmış fazlardan oluşur; gövde sıradan C++'tır:

```cpp
#if defined(__CUDACC__)
#define GSTACK_HD __host__ __device__
#else
#define GSTACK_HD
#endif
struct LdpcDec {
  struct Shared { uint32_t stop_after; /* … */ };                              // shared memory'nin tamamı
  GSTACK_HD static void run(const Args&, Shared&, uint32_t phase, uint32_t tid) noexcept;
};
// CUDA, her thread: for (uint32_t p = 0;; ++p) { K::run(a, s, p, tid); __syncthreads(); if (p >= s.stop_after) break; }
// konak, her blok:  aynı döngü; __syncthreads() yerine fazın tüm tid'leri bitirilir
```

1. Fazlar arasında yaşayan veri `Shared`'dedir; yazmaçta taşınmaz.
2. Bir faz içinde bir thread'in yazdığını başka thread okumaz; iki thread aynı sözcüğe yazmaz. Tek istisna `atomic_xor`, `atomic_add` ve `atomic_or` yardımcılarıdır.
3. **Çıkış ortaktır.** Thread kendi başına dönmez; `__syncthreads()` bloktaki tüm thread'leri bekler. Bloğu yalnız `tid 0`, `stop_after`'a faz numarası yazarak bitirir. Faz 0'da `UINT32_MAX` (iş var) veya 0 (iş yok) yazar, sonraki bir fazda o fazın numarasını. Karşılaştırma `p >= stop_after` olduğundan, bir faz ileri geçmiş `tid 0`'ın yazdığı değer geride kalan thread'i erken çıkarmaz.
4. `stop_after` ve atomik yardımcılar CUDA'da `cuda::atomic_ref`, konakta `std::atomic_ref` kullanır.
5. Gövdelerde `memset` ve `memcpy` yoktur; döngü yazılır. Konak denemesinde TSan, `memset` ile yapılan yarışı bildirmedi, döngüyle yapılanı bildirdi (ölçüm A.6).
6. NVIDIA'nın Sionna ve Aerial depolarından kod alınmaz.

### 4.13 Tanımlayıcılar, sonuçlar ve sahiplik

`descriptors.h`. Tüm yapılar `trivially copyable`'dır; `std::array` ve `StaticVector` içermez (aygıt kodunda kullanılamazlar). Adresler bölge veya havuz içi bayt ofsetidir. `kMaxPusch`, `kMaxPucch`, `kMaxPrach` `phy.md` 6.3'tendir. Blok g++ 11.4, `-Wall -Wextra` ile derlenir: `UlDesc` 11 616, `UlResult` 3456, `DlDesc` 20 704, `DlResult` 128 bayt.

```cpp
inline constexpr uint32_t kInstances = 4, kMaxLdpcCb = 32, kMaxSlotCb = 128, kMaxRachDet = 16, kNoTb = UINT32_MAX;

struct CbDesc {                                     // önceki işlerde çözülmemiş CB'ler; sıra: ağır, hafif, yalnız birleştirilen
  uint32_t soft_offset, bits_offset;                // yumuşak tampon (GPU); tb_ul bölgesinde CB'nin ilk baytı
  uint32_t llr_offset, rm_e;                        // PUSCH'un LLR dizisinde başlangıç; E_r
  uint16_t z_c, k0, n_cb, k_info, filler;           // k_info: K − F
  uint8_t  bg, i_ls, crc, tb, cb_index;             // crc: CbCrc; tb: pusch[] indeksi; cb_index: TB içindeki sıra
};
struct UciFieldDesc { uint16_t bits, coded_bits; uint32_t re_offset; };
struct PuschDesc {
  uint32_t rb_mask[4], c_init_data, c_init_dmrs[14];
  uint64_t active_rows;                             // etkin satır kümesi: HARQ kaydındaki birleşim (phy.md 4.1)
  uint32_t g_bits, tb_offset, tb_bits;              // tb_offset = kNoTb: blok yok, CB'leri yalnız birleştirilir
  float    beta_dmrs, llr_scale;
  uint16_t bwp_start, data_symbols, dmrs_symbols;   // sembol maskeleri
  uint16_t rel_shift[316];
  uint16_t cb_total, cb_ok_prev;                    // önceki işlerde çözülen CB'ler; bit = cb_index
  uint8_t  q_m, n_scid, tb_crc, combine;            // combine: 0 üzerine yaz, 1 ekle
  UciFieldDesc harq, csi1, csi2;
};
struct PucchDesc {
  uint32_t c_init_data, c_init_dmrs[2];
  uint16_t first_prb, second_hop_prb, n_rb, harq_bits, csi_bits;
  uint8_t  format, start_symbol, n_symbols, hopping, cyclic_shift, occ, sr_bits, u, v;
  float    dtx_threshold;
};
struct PrachDesc {
  uint32_t first_sample; uint16_t first_sc, n_cs, n_roots;
  uint8_t  format, start_symbol, fd_occasion; float threshold;
};
struct UlDesc {                                     // cudaHostAlloc; örnek başına bir tane
  uint32_t seq, sample_offset;                      // mutlak slot; rx_samples'ta slotun ilk örneği
  uint8_t  n_pusch, n_pucch, n_prach;               // yineleme sınırı burada değil, UlControl'dadır
  uint8_t  n_cb_heavy, n_cb_light, n_cb_merge;      // ağır + hafif ≤ kMaxLdpcCb; toplam ≤ kMaxSlotCb (phy.md 6.3)
  PuschDesc pusch[kMaxPusch]; PucchDesc pucch[kMaxPucch]; PrachDesc prach[kMaxPrach]; CbDesc cb[kMaxSlotCb];
};

struct UciResult   { uint8_t state, crc; uint16_t n_bits; float margin_db; };      // DetState, CrcStatus
struct PuschResult {                                // pusch_done
  uint8_t  state; float margin_db, sinr_db, rsrp_dbfs, rssi_dbfs, cfo_hz; int32_t timing_offset_ns;
  UciResult harq, csi1, csi2; uint32_t uci_bits[8];
};
struct PucchResult { UciResult harq, sr, csi; uint32_t bits[8]; float sinr_db, rssi_dbfs; int32_t timing_offset_ns; };
struct RachDet     { uint8_t preamble, occasion; uint16_t timing_advance; float snr_db, power_dbfs; };
struct TbResult {                                   // crc_done
  uint16_t cb_ok, cb_not_run;                       // bit = cb_index; ikisinde de yoksa CRC tutmadı
  uint8_t  tb_ok, iterations;
};
enum class CancelCause : uint8_t { None, Deadline, Released };   // yalnız CPU: l1-ul'un örnek kaydında, PUSCH başına; örnek alınırken None (4.7)
struct alignas(64) UlControl { uint32_t word; };    // cudaHostAlloc; örnek başına bir tane; bit 0–7: pusch[i] iptali, 8–11: yineleme sınırı; yalnız l1-ul yazar (4.7)
struct UlResult {                                   // cudaHostAlloc; örnek başına bir tane
  Mailbox pusch_done, pucch_done, prach_done, scl_done, crc_done;
  PuschResult pusch[kMaxPusch]; PucchResult pucch[kMaxPucch];      // ≥ 12 bitlik parçaları scl_done tamamlar
  uint32_t n_rach; RachDet rach[kMaxRachDet]; TbResult tb[kMaxPusch];
};
```

**Bit sırası** (`descriptors.h`'nin tamamı). İki tür vardır:

| Tür | i. elemanın yeri | Alanlar |
|---|---|---|
| Küme maskesi | Sözcük ⌊i / w⌋, değeri 2^(i mod w): **eleman 0 en düşük anlamlı bittir**. w: sözcüğün bit sayısı (16, 32, 64). Kullanılmayan bitler 0 | Aşağıdaki tablo |
| Bit dizisi | Sözcük ⌊i / 32⌋, değeri 2^(31 − i mod 32): **ilk bit en yüksek anlamlı bittir**. Kullanılmayan bitler 0 | `DciDesc.payload`, `SsbDesc.payload`, `PuschResult.uci_bits`, `PucchResult.bits` (parçalar tanımdaki sırayla art arda) |

| Küme maskesi | i | 1'in anlamı |
|---|---|---|
| `PuschDesc.rb_mask`, `DciDesc.rb_mask` | Taşıyıcı PRB'si p, 0 … `carrier_n_rb` − 1 (CRB = p + `offset_to_carrier`); BWP'ye veya CORESET'e göre değil | PRB, PUSCH'a veya PDCCH adayına ayrılmış |
| `DciDesc.dmrs_rb_mask` | Aynı | PRB'de PDCCH DMRS'i gönderilir |
| `DlDesc.closed[l]` | Taşıyıcının alt taşıyıcısı k = 12·p + RB içi sıra; l: slottaki sembol | RE, PDSCH verisine kapalı |
| `CsiRsDesc.re_mask` | RB içi alt taşıyıcı, 0–11; 0 en düşük frekans | CSI-RS RE'si |
| `data_symbols`, `dmrs_symbols`, `tx_symbols` | Slottaki OFDM sembolü, 0–13 | Sembol kullanılır |
| `DciDesc.info_mask` | Polar kodlayıcının giriş indeksi: u_i, 0 … N − 1 ([TS212] 5.3.1.2) | u_i bilgi veya CRC bitidir; 0 ise donmuştur. Serpiştirilmiş bitler 1'lere artan i sırasıyla yerleşir |
| `active_rows` | Temel çizgenin satırı | Satır etkin (`phy.md` 4.1) |
| `cb_ok_prev`, `cb_ok`, `cb_not_run` | `cb_index` | Alanın adı |

- `SsbDesc.payload` = Σ a′_i · 2^(31 − i), i = 0 … 31. a′: 1. karıştırmanın çıkışı ([TS212] 7.1.2); CRC24C'ye a′_0'dan başlayarak girer.
- `DciDesc.payload`'ın 0. biti DCI'nin ilk bitidir (a_0); `l1-dl`, `DciPdu.payload` baytlarını bu sözcüklere çevirir.
- TB baytlarında ilk bit, baytın en yüksek anlamlı bitidir (`phy.md` 4.1).

`DlDesc` aynı kurala uyar: PDU yapıları (`phy.md` 6.3) GPU'ya verilmez; `l1-dl` c_init'leri, kod parametrelerini, PRB eşlemesini, Polar bilgi konumlarını ve kapalı RE maskesini hesaplar.

```cpp
inline constexpr uint32_t kMaxDlDci = 96, kMaxDlCsiRs = 12;   // 2 · kMaxPdcch · kMaxDci; kMaxCsiRs + kMaxPeriodicCsiRs

struct DlCbDesc {                                   // DL'de çözülmüş CB yoktur: TB'nin tüm CB'leri, sırayla
  uint32_t first_bit, out_offset, rm_e;             // TB içindeki ilk bit; TB'nin kodlanmış bit dizisindeki yeri; E_r
  uint8_t  tb, cb_index;                            // pdsch[] indeksi; TB içindeki sıra
};
struct PdschDesc {
  uint32_t tb_offset, tb_bits, g_bits;              // tb_dl bölgesinde bayt ofseti; A; G
  uint32_t c_init_data, c_init_dmrs[14];            // DMRS: sembole göre, SCID dahil
  float    amplitude, dmrs_amplitude;               // doğrusal; ikincisi β_DMRS dahil
  uint16_t z_c, k0, n_cb, k_info, filler;           // TB'nin tüm CB'lerinde aynı; k_info: K − F, CB CRC'si dahil
  uint16_t data_symbols, dmrs_symbols;              // sembol maskeleri
  uint16_t first_re[14];                            // o sembolün ilk veri RE'sinin TB içindeki sırası
  int16_t  dmrs_rb_offset;                          // PRB p'nin DMRS dizisindeki RB'si: p + dmrs_rb_offset (CRB0 veya CORESET0)
  uint8_t  bg, i_ls, q_m, tb_crc, n_cb_total, n_rb; // tb_crc: CbCrc
  uint8_t  dmrs_port;                               // 0–3: port 1000–1003, tip 1
  uint8_t  prb[106];                                // VRB sırasıyla taşıyıcı PRB'si (serpiştirme uygulanmış)
};
struct DciDesc {
  uint32_t payload[5], info_mask[16];               // bit dizisi; küme maskesi: Polar bilgi ve CRC konumları (N ≤ 512)
  uint32_t c_init_data, c_init_dmrs[3];             // DMRS: CORESET sembolüne göre
  uint32_t rb_mask[4], dmrs_rb_mask[4];             // adayın PRB'leri; DMRS'lilerin (allContiguousRBs'te daha geniş)
  float    amplitude;
  uint16_t n_bits, rnti, coded_bits;                // CRC'siz yük; CRC'yi karıştıran RNTI; E = 108 · AL
  int16_t  dmrs_rb_offset;
  uint8_t  start_symbol, n_symbols, n_log2, rm_mode;   // rm_mode: 0 tekrar, 1 delme, 2 kısaltma
};
struct SsbDesc {
  uint32_t payload, c_init_data, c_init_dmrs;       // payload: serpiştirme ve 1. karıştırmadan sonraki 32 bit, a′_0 bit 31'de
  uint16_t scramble_offset, first_sc;               // v · 864; ızgarada SSB'nin 0. alt taşıyıcısı
  uint8_t  start_symbol, dmrs_shift;                // dmrs_shift: N_ID mod 4
  float    amplitude, pss_amplitude;
};
struct CsiRsDesc {
  uint32_t c_init; float amplitude;
  uint16_t first_rb, n_rb, re_mask;                 // taşıyıcı PRB'si; RB içi 12 bit
  uint8_t  symbol, density_x2;                      // yoğunluk · 2: 6, 2, 1 (1: re_mask yalnız çift veya tek RB'de)
  uint8_t  rb_parity;                               // density_x2 = 1 iken CRB'nin tekliği
};
struct DlDesc {                                     // cudaHostAlloc; örnek başına bir tane
  uint32_t seq, sample_offset;                      // mutlak slot; tx_samples'ta slotun ilk örneği
  uint16_t offset_to_carrier, tx_symbols;           // PRB 0'ın CRB'si; yayınlanan semboller, kalanı sıfır örnek
  uint8_t  n_ssb, n_dci, n_csi_rs, n_pdsch, n_cb;   // n_cb ≤ kMaxSlotCb
  SsbDesc ssb; PdschDesc pdsch[kMaxPdsch]; CsiRsDesc csi_rs[kMaxDlCsiRs];
  DlCbDesc cb[kMaxSlotCb]; DciDesc dci[kMaxDlDci];
  uint32_t closed[14][40];                          // sembol · 1272 RE: 1 = PDSCH verisine kapalı (DMRS, verisiz CDM grubu, SSB, reserved)
};
struct DlResult { Mailbox dl_done; uint32_t clipped; };   // clipped: kırpılan örnek sayısı
```

| `DlDesc` | Kural |
|---|---|
| Kapalı RE maskesi | Slotta tektir: PDSCH'ler ayrık RE'lerdedir (L2 sağlar, L1 denetlemez; `phy.md` 6.3), her bit o RE'nin sahibi olan PDSCH'e göre kurulur. `rate_match_ssb` ve `reserved` yalnızca o PDU'nun PRB'lerinde uygulanır |
| PDCCH eşlemesi | REG demeti CORESET'in bütün sembollerini kapsar, bu yüzden aday bir PRB kümesidir (`rb_mask`); QPSK sembolleri DMRS dışındaki RE'lere önce frekans, sonra zaman sırasıyla konur ([TS211] 7.3.2.2, 7.3.2.5) |
| CSI-RS | İlk sürümde satır 1 ve 2 (`phy.md` 2.4): dizi indeksi, CRB n için ⌊n · yoğunluk⌋ + RB içindeki sıra ([TS211] 7.4.1.5.3) |
| Sabit tablolar | PSS, SSS, PBCH'in Polar bilgi konumları, faz telafisi, twiddle, DL RMS ölçeği Config'te kurulur; tanımlayıcıda yoktur |
| `info_mask`, `rm_mode` | `l1-dl`, (K, E) çiftine göre saklar; aynı DCI boyunda yeniden hesaplanmaz |

| Konu | Kural |
|---|---|
| Hesabı kim yapar | c_init, k0, E_r, N_cb, satır kümesi (`received_rows()`), `rel_shift`, CB sırası ve dalga türü CPU'da. GPU PDU yorumlamaz |
| **Dalga ve blok → CB** | `cb[]` sırası: `n_cb_heavy` ağır, `n_cb_light` hafif, `n_cb_merge` yalnız birleştirilen. (a, b) türünde önce ağır, sonra hafif dalgalar çalışır. Ağır dalga w (0 … b − 1), blok k (0–7): i = 8w + k. Hafif dalga v (0 … a − 1), blok k (0–15): i = 8b + 16v + k. i ≥ `n_cb_heavy` + `n_cb_light` ise blok ilk fazda çıkar. `n_cb_heavy` ≤ 8b olduğundan hafif dalgaya ağır CB düşmez; ağır dalganın boş blokları sıradaki hafif CB'leri alır. w, v ve b düğümün sabit parametresidir |
| **Çözülmüş CB'nin durumu** | Tek sahibi `l1-ul`'un HARQ kaydıdır: `cb_ok_mask` (bit = `cb_index`). `crc_done` gelince `cb_ok_mask \|= tb[i].cb_ok`. Yeniden iletimde yalnız maskede olmayan CB'ler `cb[]`'ye konur; `rate_recover` ve `ldpc_dec` yalnız `cb[]`'yi işler. Atlanan CB'lerin LLR'leri `llr_offset` ile geçilir. GPU bu durumu saklamaz |
| Yalnız birleştirme | Süreye sığmayan TB'nin (4.7) ve `tb_ul` bloku olmayan TB'nin CB'leri `cb[]`'nin sonundadır: `rate_recover` işler, `ldpc_dec` görmez. `l1-ul` bunları `cb_not_run` sayar; başka CB yoksa `G_LD` başlatılmaz |
| TB CRC | `tb_finish`, `cb_ok_prev \| cb_ok` tüm CB'leri kapsıyorsa hesaplar; önceki CB'lerin bitlerini `tb_ul` blokundan okur. Kapsamıyorsa `tb_ok = 0` |
| DTX | `pusch[i].state = Dtx`; o TB'nin `tb[i]`'si `cb_ok = 0`, `cb_not_run` = `cb[]`'deki tüm CB'ler |
| `CrcEntry`, ilk uyan | İptal nedeni `Released` → `NotProcessed`; `state = Dtx` → `Dtx`; blok yok → `Present`, `PoolExhausted`; `cb_not_run ≠ 0` (nedeni `Deadline` veya süreye sığmama) → `Present`, `tb_ok = false`, `deadline_hit = true`; `tb_ok = 0` → `Present`, `tb_ok = false`; `tb_ok = 1` → `Present`, `tb_ok = true` ve ardından `RxData` (`phy.md` 4.1, 6.1) |
| **Üzerine yazma** | Örneğin tanımlayıcısı ve sonucu, o örneğin başlatılan tüm çizgelerinin posta kutularında `seq` görülene kadar CPU'da değişmez. DL'de `dl_done`; UL'de `G_UF`/`G_UC` için dördü, `G_LD` başlatıldıysa `crc_done` da. Sonra örnek boş listesine döner |
| Örnek seçimi | Boş listesinden; slot numarasından türetilmez. Kapasite (hesap): çözme en çok 1850 µs = 4 slot sürer, 5 ms'de 2 UL + 1 S slotu vardır; 4 örnek yeter |
| `seq` | Mutlak slot numarası. Açılışta posta kutuları `UINT32_MAX`'tır. CPU, beklediği `seq` dışında bir değeri yok sayar |
| Yazma sırası | CPU tanımlayıcıyı `cudaGraphLaunch`'tan önce yazar; başlatma sıralamayı sağlar. GPU sonucu, `seq`'ten önce yazar (4.7) |

---

## 5. NEON

NEON iki işe yarar: CPU'da kalan işler ve GPU olmadan çalışan `CpuL1` yedeği. Yedek yolun hedefi **20 MHz**'tir; 40 MHz yalnızca GPU iledir (karar).

| Dosya | Gerekli mi | Gerekçe |
|---|---|---|
| `common/crypto/aes_armce.cpp` (CTR, CMAC) | **Zorunlu** | PDCP ve NAS her zaman CPU'dadır |
| `common/crypto/snow3g_armce.cpp` | **Zorunlu** | NEA1/NIA1 zorunlu algoritmadır (`ran-protocols.md` 4.4) |
| `radio/uhd/sc12_neon.cpp` | **Zorunlu** | UHD 4.11'in NEON dönüştürücüleri yalnızca `sc16` ve `fc32` içindir ([UHD-NEON]); `sc12` skaler kalır |
| `crc/crc_armce.cpp` | GPU'suz 20 MHz | TB ve CB CRC'si, ayrıca her LDPC yinelemesinde CB CRC'si |
| `ldpc/cpu/ldpc_dec_neon.cpp` | GPU'suz 20 MHz | 6,80 M kenar mesajı/slot (`phy.md` 5.2) skaler kodla sığmaz |
| `ldpc/rate_match_neon.cpp` | GPU'suz 20 MHz | 58 752 LLR/slot, bayt işlemi: 16 şerit |
| `modulation/demapper_neon.cpp` | GPU'suz 20 MHz | Aynı LLR sayısı |
| `ofdm/ofdm_neon.cpp` | GPU'suz 20 MHz | Örnek dönüşümü ve faz telafisi, slot başına 11 520 örnek; FFT, FFTW'dedir |
| `mapper`, `channel_est`, `equalizer`, `pucch`, `prach`, `polar_scl`, `short_block` | **Yazılmaz**; skaler kullanılır | Slot başına 612–7344 RE veya ≤ 36 864 işlem; g++ skaler döngüyü NEON'a kendisi çevirir. Aygıtta süre tutmazsa tek tek eklenir |
| ZUC (NEA3/NIA3) | Yazılmaz | İsteğe bağlı algoritma, 3. aşama (`ran-protocols.md` 4.4) |

**256 bitten 128 bite geçiş:**

| Konu | AVX2 | NEON |
|---|---|---|
| `int8` şerit; Z_c = 384 | 32; 12 vektör | 16; 24 vektör |
| Kısmi son vektör | Z_c, 32'nin katı değilse | Z_c, 16'nın katı değilse: daha az Z_c'de |
| Sarma kopyası (çalışma alanı) | 32 bayt | 16 bayt |
| İşaret uygulama | `_mm256_sign_epi8` | Karşılığı yok: `(x ^ m) − m`, m = işaret maskesi |
| Seçme | `blendv` | `vbslq_s8` |
| Doymalı toplama, çıkarma, mutlak değer | `adds`, `subs`, `abs` | `vqaddq_s8`, `vqsubq_s8`, `vqabsq_s8`. −128'in mutlak değeri 128 yerine 127 çıkar; mesaj sınırı 126'yı aşmadığı sürece sonuç değişmez |
| Bit maskesi çıkarma | `movemask` | Karşılığı yok; `vshrn` veya `vaddv` ile |
| Karmaşık çarpma | `fmaddsub` | `vld2q_f32` ile ayrık gerçek/sanal, `vfmaq`/`vfmsq` |
| CRC | `VPCLMULQDQ`, 256 bit | `vmull_p64`, 128 bit; dört şeritli katlama, üçlü XOR yok |
| AES | AES-NI, VAES | `vaeseq_u8` + `vaesmcq_u8`; tur anahtarı XOR'u turun **başındadır**, anahtar sırası buna göre kayar |

- Bellek düzeni değişmez: `phy.md` 4.1 veri düzeni vektör genişliğine bağlı değildir. Dönüşüm yalnızca çalışma alanındadır.
- AES-CTR 8 blok, CMAC 4 paket iç içe (`ran-protocols.md` 4.4 düzeni).
- SNOW 3G: S1 kutusu Rijndael S kutusunu kullanır ([SNOW3G] 3.3.1), `AESE` ile hesaplanır; S2'nin S_Q kutusu 256 baytlık tablodur, `vqtbl4q_u8` ile okunur. NIA1'in 64 bit GF çarpımı `vmull_p64` iledir.

Derleme bayrakları (`cmake/arch_aarch64.cmake`): taban `-march=armv8.2-a -mtune=cortex-a78ae`; yalnızca `_armce.cpp` sonekli dosyalar için `+crypto`. İkisi de g++ 11.4'te vardır; AES-128 (FIPS-197 örneği), PMULL ve doymalı toplama `qemu-aarch64` altında doğru sonuç verdi (ölçüm A.2).

---

## 6. Thread'ler ve yük

### 6.1 Yerleşim ve varsayımlar

| CPU | Thread (öncelik) | Doluluk, 40 MHz (hesap veya hedef) |
|---|---|---|
| 0–1 | İşletim sistemi, tüm diğer kesmeler, `nvgpu`; OTHER: `ran-cp`, `core-ctrl` (nice −10), `log`, `metrics`, `trace`, IMS sunucusu; UHD günlük thread'leri (F1) | ölçülecek |
| 2 | xHCI kesmesi, `usb-evt` (F95), `radio-evt` (F94) | ≤ %30, hedef |
| 3 | `radio-rx` (F90), `radio-tx` (F88) | %28: dönüştürme (28 + 24) µs/slot + 18 çağrı · ≤ 5 µs |
| 4 | `ran-slot` (F80) | %20 ortalama (100 µs/slot); en kötü %60 |
| 5 | `l1-dl` (F79), `l1-ul` (F70) | %26: DL 10 · 82 µs + UL/S 3 · 160 µs, 5 ms'de |
| 6 | `ran-up` (F50) | ≤ %30 (`ran-protocols.md` 11) |
| 7 | `core-upf` (F10) ve onun yazılım kesmeleri | %36: UPF %17 + NAT %19 |

- Tüm çekirdekler aynıdır: P/E ayrımı yoktur, `ThreadPlan`'da yalnız `p` sınıfı kullanılır.
- `ran-slot` ve `l1-dl` ayrı CPU'dadır; MAC'in uzun slotu DL L1'i geciktirmez.
- Dönüştürme: `platform.md` 1.2'deki AVX2 çevrimlerinin 2 katı / 1,4976 GHz (varsayım: 128 bit yarı hız). UPF ve NAT: `platform.md` 2.4'teki 1,5 GHz E çekirdek değerleri (varsayım: A78AE aynı çevrimde).

GPU varsayımları:

| Girdi | Değer | Dayanak |
|---|---|---|
| Çizge başlatma | 20 µs, CPU süresi; iş bundan sonra başlar | [GRAPH-ORIN]: AGX Orin'de kullanıcı ölçümü. Ampere masaüstünde 2,5 µs ([GRAPH-CT]) |
| Düğüm | 5 µs çalışma + 5 µs geçiş | varsayım; geçiş [DEP]'teki en büyük değerin ~2 katı |
| `G_DL` / `G_UF` / `G_UC` | 50 / 40 / 43 µs; Polar SCL ayrıca 101 (N = 512) | hesap: 5 düğüm; 4 düğüm; 4 düğüm + posta kutuları, art arda |
| LDPC, kenar mesajı başına | 30,8 komut (paketli); 47 (tek şeritli) | 4.8'deki sayım; GPU komutu değildir |
| LDPC verimi η: gerçekleşen / üst sınır komut hızı | 0,3 ve 0,5 | **varsayım; modelin en zayıf girdisi** |

FFT ve modülasyonun hesap yükü süreyi belirlemez: 14 sembolün FFT'si 1,14 MFLOP'tur (`phy.md` 5.2), 2,40 TFLOP/s'in %20'siyle 2,4 µs (hesap).

### 6.2 UL çözme süresi

**Durum: 40 MHz'in sığdığı kanıtlı değildir; aygıtta hiçbir süre ölçülmedi, sonucu O-5 belirler.** Aşağıdakiler zaman adımlı hesaptır. Tek büyüklük belirleyicidir: **T8**, ağır (46 satır) bir CB'nin tek SM'de 8 yinelemesinin süresi.

**Gereken hız** (kabul sınırı; η'dan bağımsız). Koşul: art arda iki UL slotunda da 4. iletim, 256QAM, tüm PRB'ler, erken durma yok, her tikte `G_DL`, 1173 MHz, iki çözme de t_son'a (4.7) kadar biter:

| En düşük yineleme, iki slotta | 8 | 7 | 6 | 5 | 4 |
|---|---|---|---|---|---|
| 40 MHz (14 CB, 2 dalga): T8 ≤ | **400 µs** | 455 | 528 | 629 | 777 |
| 20 MHz (7 CB, 1 dalga): T8 ≤ | **786 µs** | 891 | 1028 | 1216 | 1486 |

- Sınırların arasında ortak plan (4.7) slot 8'e bir yineleme fazla verebilir: 40 MHz'te T8 ≤ 426'da 8 / 7, 489'da 7 / 6, 574'te 6 / 5, 695'te 5 / 4; 20 MHz'te 836, 955, 1114 ve 1337 (hesap). 40 MHz'te 777, 20 MHz'te 1486 µs'nin üstünde slot 9'un TB'si çözülmez.
- Slot başına toplam LDPC süresi 40 MHz'te ≤ 820 µs, 20 MHz'te ≤ 795 µs'dir (hesap: dalga başına T8 + 10). Aynı slotta Polar SCL (N = 512) de varsa 8 yineleme için sınır 352 / 692 µs'ye iner.
- Hesapta `l1-ul` 37 µs'de uyanır (p99,9). Örnek varışında 150 µs geç uyanırsa sınır o slotta 373 / 734 µs'dir; tahmini bitiş gerçek başlangıçtan hesaplandığı için süre aşılmaz, yalnızca yineleme azalır.

**Beklenen hız:**

| Kaynak | T8, 1173 MHz | 40 MHz, 8 yineleme | 20 MHz, 8 yineleme |
|---|---|---|---|
| Paketli gövde, η = 0,5 | 398 µs | Tam sınırda sığar (T8 payı 2 µs) | Sığar |
| **Paketli gövde, η = 0,3** | **664 µs** | **Sığmaz; 5 / 4 yineleme sığar** | Sığar |
| Tek şeritli gövde, η = 0,3 | 1022 µs | Sığmaz; slot 8 4 yinelemeyle çözülür, slot 9 çözülmez | Sığmaz; 6 / 6 yineleme sığar |
| Yayımlanmış ölçüm (Sionna-RK, DGX Spark), Orin NX'e ölçeklenmiş | 400–1850 µs | Belirsiz | Belirsiz |

- Son satır: 10 CB, tam çizge, 8 yineleme 279 µs; tek CB ≈ 110 µs ([SRK-LDPC]). Eklenen CB başına 18,8 µs (hesap: (279 − 110) / 9). Darboğaz bellekse 273 / 102,4 GB/s = 2,7 katı, hesap gücüyse 6144 · 2,4 GHz / (1024 · 1,173 GHz) = 12,3 katı sürer; · 8 SM. Darboğazın hangisi olduğu yayımda yazmaz.
- O çözücü flooding çizelgesini kullanır ve yineleme başına iki çekirdek başlatır; bizimki katmanlıdır ve döngü çekirdeğin içindedir. Aynı hızı alacağımızın da daha iyisini alacağımızın da kanıtı yoktur.
- T8 = 316 · 384 · 8 · 30,8 / (128 · 1173 MHz · η) = 199 µs / η (hesap). 40 MHz'te 8 yineleme η ≥ 0,50, 20 MHz'te η ≥ 0,25 ister.

**Yük sınıfına göre yineleme sınırı**, 4.7'nin ortak planıyla; iki slotta aynı yük, slot 8 / slot 9 (parantezde iki slottan geç olanın bildirimi, kendi örnek varışından µs; sınır 1850; "—": TB çözülmez, zamanında `deadline_hit` ile bildirilir):

| Yük | 40 MHz: paketli 0,3 | paketli 0,5 | tek şeritli | 20 MHz: paketli 0,3 | paketli 0,5 | tek şeritli |
|---|---|---|---|---|---|---|
| İlk iletim, MCS 27: 14 / 7 CB, 4 satır | 8 / 8 (636) | 8 / 8 (509) | 8 / 8 (993) | 8 / 8 (477) | 8 / 8 (413) | 8 / 8 (563) |
| İlk iletimin en ağırı, MCS 20: 10 / 5 CB, 13 satır, 144 kenar | 8 / 8 (1220) | 8 / 8 (763) | 7 / 6 (1573) | 8 / 8 (619) | 8 / 8 (498) | 8 / 8 (941) |
| 2. iletim, MCS 27: 14 / 7 CB, 27 / 26 satır, 202 / 197 kenar | 7 / 7 (1545) | 8 / 8 (1028) | 5 / 4 (1529) | 8 / 8 (864) | 8 / 8 (565) | 8 / 8 (1334) |
| **2. iletimin en ağırı, MCS 20:** 10 / 5 CB, 45 / 44 satır, 312 / 307 kenar | **5 / 4 (1555)** | 8 / 8 (1653) | 4 / — (1519) | 8 / 8 (1350) | 8 / 8 (837) | 6 / 6 (1549) |
| 3. iletim, MCS 27: 37 / 36 satır, 248 / 243 kenar | 6 / 6 (1643) | 8 / 8 (1330) | 5 / — (1512) | 8 / 8 (1031) | 8 / 8 (623) | 8 / 8 (1631) |
| 4. iletim: 46 satır, 316 kenar | **5 / 4 (1574)** | 8 / 8 (1673) | 4 / — (1532) | 8 / 8 (1388) | 8 / 8 (848) | 6 / 6 (1592) |

- En ağır yük MCS 27 değildir. İlk iletimde MCS 20'nin kenar sayısı MCS 27'nin 1,35 katıdır. 2. iletimde MCS 17–26 (9–13 CB) 30–45 satır işletir: hafif dalgaya girmez, iki ağır dalga ister. MCS ≤ 16'da CB sayısı ≤ 8'dir; tek dalga yeter ve her iletimde 8 yineleme sığar (hesap, tablo 2'nin tüm MCS'leri; Ek A.7).
- η = 0,3'te 40 MHz'in sınırı (slot 8 / 9), MCS 17 → 27 sırasıyla: 2. iletim 6/5, 6/6, 7/6, 5/4, 5/4, 5/5, 6/6, 6/6, 7/6, 7/7, 7/7; 3. iletim 5/5, 5/5, 6/5, 5/4, 5/4, 5/5, 5/5, 6/5, 6/5, 6/6, 6/6; 4. iletim hepsinde 5/4.
- 918 MHz'te (P3768), aynı gövde ve η = 0,3 ile 20 MHz sığar: 8 yineleme; yalnız MCS 20'nin 2. iletiminde 8 / 7 (1605 µs), 4. iletimde 7 / 7 (1544 µs). 40 MHz'te yalnız ilk iletim 8 yinelemeyle sığar; MCS 20'nin 2. iletiminde ve 4. iletimde slot 8 5 yinelemeyle çözülür, slot 9 çözülmez.
- 408 MHz'te (25 W kipi) 20 MHz'te bile art arda iki 4. iletimin ikincisi çözülmez; bu kip kullanılmaz.

**Hızlandırma yolları ve etkisi:**

| Yol | Etki | Dayanak | Hesaba katıldı mı |
|---|---|---|---|
| Katmanlı çizelge | 8 katmanlı yineleme, flooding'in 12–16 yinelemesine denktir: 1,5–2 kat az yineleme | ölçüm A.5 | Evet (algoritma zaten böyle) |
| `int8` paketleme, 4 şerit | Aynı komut setinde **1,5 kat** (aarch64'te kenar mesajı başına 73 → 48 komut). Bedeli: CB başına 12 yerine 3 warp, η düşebilir | ölçüm A.1; 4.8 | Evet; η'daki düşüş bilinmiyor |
| Yarım duyarlık (`fp16` · 2) | En çok 2 kat; mesajlar 2 bayt olur, 46 satırda 243 KB, shared'e (163 KB) sığmaz | hesap: 316 · 384 · 2 | Seçilmedi |
| Etkin satır kümesi | 2. iletimde kenar 270 → 202 (40 MHz), 265 → 197 (20 MHz); 3. iletimde 316 → 248 / 243. η = 0,3, 40 MHz: MCS 27'nin 2. iletiminde sınır 6 / 5'ten 7 / 7'ye, 3. iletiminde 5 / 4'ten 6 / 6'ya çıkar. En ağır yükte (4. iletim) kazanç yoktur | `phy.md` 4.1 | Evet |
| CB toplu işleme | Tek CB 110, 10 CB 279 µs: CB başına 3,9 kat | [SRK-LDPC] | Evet (dalga) |
| Erken durma | Ortalama yineleme 3,0–6,3 (8 yerine): 1,3–2,7 kat. En kötü durumda **sıfır**: çözülemeyen CB sınıra kadar döner | ölçüm A.5; [SRK-LDPC] tablosunda eşik altında kazanç yok | **Hayır** |

**Yetişmezse tanımlı davranış.** O-5'te ölçülen T8 hangi satıra düşerse o yapılandırma kullanılır:

| T8 | 40 MHz | 20 MHz |
|---|---|---|
| ≤ 400 µs | Kısıt yok | Kısıt yok |
| 400–528 | L1 yineleme sınırını kendisi 8 / 7 … 6 / 6'ya indirir (4.7), yalnızca art arda iki ağır slotta: 4. iletim, 3. iletim ve MCS 17–26'nın 2. iletimi. **BLER bedeli** (`phy.md` 5.3): 37 ve 46 satırlık birleşimlerde (RV 0 + 2 + 3 ve tümü) 8 ile 6 arasında ölçülen fark yoktur. RV 0 + 2'de yalnız 28 satır ölçüldü ve 6 yinelemede kayıp vardır: 1,5 dB'de 0 → 0,040, 1,0 dB'de 0,405 → 0,995. 2. iletimin 30–45 satırlık kümeleri ölçülmedi (Bölüm 10) | Kısıt yok |
| 528–786 | L2, UL slotu başına toplam CB'yi 8'le sınırlar (`ul_max_cb_per_slot: 8`): yük tek dalgaya iner ve 8 yineleme sığar. Tam bantta MCS ≤ 16; UL tepe hızı 45,1 → 25,8 Mb/s (hesap: TBS 112 648 → 64 552, 7D1S2U). Sınır olmasaydı iki 4. iletim 6 / 5 … 4 / 4 yinelemeye iner, 777 µs'nin üstünde slot 9 çözülmezdi. **Beklenen T8 (664 µs) bu satırdadır** | Kısıt yok |
| 786–1486 | Açılmaz | Yineleme sınırı 8 / 7 … 4 / 4'e iner |
| > 1486 | Açılmaz | Art arda iki 4. iletimin ikincisi çözülmez: `CudaL1` bu haliyle kabul edilmez, çözücü yeniden yazılır |

Planın kabul etmediği TB her satırda 4.7'deki kuralla `deadline_hit` ile zamanında bildirilir; DL ve UCI etkilenmez.

- GPU doluluğu (hesap, 5 ms, 40 MHz, paketli 0,3): MCS 27'nin ilk iletiminde %25, en kötüde %44.
- Bilinen dış etki: 1 s ızgarasında, GPU bellek yazma yükü değişince tüm bellek erişimlerinin 20–23 µs durduğu bildirilmiştir; kapatma ayarı yoktur ([EMC]). t_son bunu ayrıca saymaz; süren yinelemeyi en çok 23 µs uzatır ve 150 µs'lik uyanma payının p99,9'da boş kalan 113 µs'sinden karşılanır (hesap: 150 − 37).

### 6.3 GPU'suz 20 MHz

Plan `configs/host/orin-nx-cpu.yaml`: CPU 4 `ran-slot`, `l1-dl`; CPU 5 `l1-ul`, işçi 0; CPU 6 `l1-rx`, işçi 1; CPU 7 işçi 2, `ran-up`; `core-upf` CPU 1'de.

LDPC (hesap; varsayım: NEON çevrimi = `phy.md` 5.3 P çekirdek çevriminin 2 katı; 1,4976 GHz): CB başına ilk iletim 103 µs, 46 satır 331 µs. CB bölünmediğinden 14 CB'nin 5'i bir işçiye düşer: iki UL slotu 514 / 1656 µs (hesap: 5 · 103, 5 · 331). Ön uç ve kesintiler eklenmemiştir.

### 6.4 Ölçüm planı

Koşul: 1.4'teki güç yolu, `jetson_clocks`, 2.6 ayarları. Süre sınırları 1173 MHz içindir. Sıra zorunludur; bir adım kabul edilmeden sonraki geçilmez. Araç: `gstack-gpu-probe` (`src/tools/gpu_probe`), `gstack-rt-probe`, `gstack-radio-probe`.

| # | Deneme | Kabul | Tutmazsa |
|---|---|---|---|
| O-1 | `zcat /proc/config.gz` ile 2.3 tablosu; `modprobe -a sctp esp4 seqiv nft_masq` ve deneme SA'ları (2.4); HWCAP; `nvpmodel -q`; 4 KB ve 2 MB sayfalı bölgenin `cudaHostRegister` ile kaydı; GPU'nun CPU önbelleğindeki veriyi görmesi (10⁶ tur) | Tümü var; en az 4 KB sayfa kaydedilir; 0 bayat okuma | 2.4; `page_size: 4k` |
| O-2 | Boş çizge: başlatmadan posta kutusunun görülmesine, 10⁶ kez, F79; 8 ve 32 kuyruk | p99,9 ≤ 40 µs, en çok ≤ 150 µs | RT çekirdek; tek stream düzeni |
| O-3 | 1–16 düğümlü boş zincir | Düğüm başına ≤ 5 µs | Düğümler birleştirilir |
| O-4 | `G_DL`, 46 satırlık LDPC sürekli çalışırken | `G_DL` p99,99 ≤ 123 µs (4.10) | 4.6'daki yedeklerden biri ve onun ölçütü: 183 µs veya 4 + 4 bölmeyle 123 µs |
| O-5 | T8 ve `G_LD`: 1, 7, 8, 10, 14 CB; 4, 13, 27, 37, 46 satır; 8 yineleme; paketli ve tek şeritli gövde; hafif dalgada blokların SM'lere dağılımı; `nvcc`'nin ürettiği komut sayısı | 40 MHz: T8 ≤ 400 µs ve ≤ 820 µs/slot. 20 MHz: T8 ≤ 786 µs ve ≤ 795 µs/slot | 6.2'deki "Yetişmezse" tablosu |
| O-6 | `G_DL`, `G_UF` ve `G_UC` tek başına; 32 PUCCH, PRACH, Polar SCL | `G_DL` ≤ 123 µs. Örnek varışından: PRACH ≤ 350 µs; UCI hedef ≤ 350, kesin ≤ 850 µs | 3.2 son paragraf |
| O-7 | `cyclictest`, `gstack-rt-probe`, 1 saat, CPU 2–7, tam GPU yükü altında | `platform.md` 2.7 | RT çekirdek |
| O-8 | `gstack-radio-probe`, 46,08 MS/s `sc12`, 1 saat; `d` | `slot_lost_tx = 0`, `rx_overflow = 0`, `d` ≤ 150 µs | Başka port; USB kesme yükü incelenir |
| O-9 | 40 MHz tam yük, 30 dakika | GPU ve CPU saati sabit, OC sayaçları 0, ≤ 90 °C, `VDD_IN` ≤ 40 W (P3768'de ≤ 25 W) | Soğutma; güç kipi |
| O-10 | `phy.md` 8.2 ortak testleri, `CudaL1` ile aygıtta. 40 MHz BLER testi, yineleme sınırının indiği iletimleri de kapsar: MCS 17–27, 2.–4. iletim, art arda iki dolu UL slotu; L1'in o anda uyguladığı sınırla (7.3) | Tüm satırlar; sınırın 8'in altına indiği her iletimde ölçülen BLER, 8 yinelemeli BLER'le birlikte yazılır | — |
| O-11 | 20 MHz hücre; telefon; ses. 40 MHz yalnızca O-5 onun satırını açıyorsa | `platform.md` 7.2; `ims.md` 10.2 | — |
| O-12 | 24 saat dayanıklılık | `platform.md` 7.2 | — |

O-2 ve O-5, aygıt geldiğinde `CudaL1` bitmeden, bağımsız denemelerle yapılır: tasarımın dayandığı iki ölçülmemiş varsayım bunlardır.

---

## 7. Derleme ve test

### 7.1 Seçenekler ve preset'ler

`GSTACK_ENABLE_CUDA=OFF|HOST|ON`:

| Değer | Derlenen | Gereken |
|---|---|---|
| `OFF` | `CudaL1` derlenmez; `l1_backend: cuda` süreci başlatmaz | — |
| `HOST` | `CudaL1` + `host_runtime.cpp`; yalnızca testler için | g++; CUDA gerekmez |
| `ON` | `HOST` + `cuda_runtime.cu` | CUDA 13.2 araç takımı |

| Preset | Makine | Ayar |
|---|---|---|
| `dev`, `asan`, `tsan`, `coverage` | Dizüstü | `HOST` (varsayılan) |
| `release` | Dizüstü | `OFF` |
| `nvcc-check` | Dizüstü | `ON`, yalnızca `gstack_phy_cuda` nesneleri derlenir; bağlanmaz, koşmaz |
| `aarch64-cross` | Dizüstü → arm64 | Çapraz g++; NEON çekirdek testleri; `GSTACK_ENABLE_UHD=OFF`, `HOST` |
| `orin-release`, `orin-dev` | Aygıtta | `ON`, UHD açık |

- **Karar: hücrede çalışan ikili aygıtta yerel derlenir.** Jetson için çapraz CUDA paketi (`cuda-cross-aarch64`) NVIDIA deposunda 12.9'da biter; 13.2 sürümü `ubuntu2204` ve `ubuntu2404` çapraz depolarında yoktur ([CUDA-REPO]). Kılavuz da `arm64-jetson` çapraz geliştirmeyi yalnızca Ubuntu 22.04'te destekler ([CUDA-INST] 9).
- `nvcc` bayrakları: `-arch=sm_87 -std=c++20 --Werror all-warnings`. nvcc C++20'yi GCC ≥ 10 ile, konak derleyicisi olarak GCC 6–15'i destekler ([CUDA-INST] 2.3): dizüstünde g++ 11.4, aygıtta g++ 13.3.
- Kod iki derleyiciyle de uyarısız derlenir. `std::format` ve `<expected>` 13.3'te bulunsa da kullanılmaz; taban g++ 11.4'tür.

### 7.2 Çapraz derleme ve qemu

- `cmake/toolchain_aarch64.cmake`: `aarch64-linux-gnu-g++`, `CMAKE_CROSSCOMPILING_EMULATOR=qemu-aarch64-static`; `ctest` testleri kendiliğinden qemu ile koşar.
- Kapsam: `common/crypto`, `crc`, `ldpc/cpu`, `rate_match`, `demapper`, `ofdm`, `sc12` çekirdekleri ve skaler eşleri. Çekirdek arayüzleri düz türdür; bağımlılık yalnızca gtest'tir ve `/usr/src/googletest`'ten arm64 için derlenir. arm64 sistem kitaplığı gerekmez.
- Testler statik bağlanır.
- qemu yalnızca **doğruluk** içindir. Süre ölçülmez, bellek sıralaması hataları görülmez; onlar aygıttadır (`tsan` dizüstünde koşar).

### 7.3 `CudaL1`'i GPU olmadan sınama

Dizüstünde NVIDIA GPU'su yoktur (ölçüm A.3); CUDA çekirdeği orada çalıştırılamaz.

| Soru | Yanıt |
|---|---|
| Derlemek için CUDA araç takımı gerekir mi? | `HOST` için hayır. `cuda_runtime.cu` ve çekirdeklerin `nvcc` ile derlendiğini görmek için evet: `nvcc` ve `cudart` başlıkları. GPU ve sürücü gerekmez |
| GPU'suz doğruluk testi mümkün mü? | Evet, 4.12'deki faz biçimi sayesinde: aynı çekirdek gövdeleri konakta thread döngüsüyle koşar. LDPC gövdesiyle denendi (ölçüm A.1) |
| `HostRuntime` ne yapar? | `GraphSpec`'i kendi thread'lerinde yürütür, posta kutusunu aynı `release` ile, çizgenin **sanal** bitiş anı gelince yazar. Süre konak hızından değil, testin verdiği tablodan gelir (aşağıda); gecikme ve öncelik eklenebilir, süre sınırı ve iptal testleri böyle yapılır |

**`HostRuntime` kipleri** (`GSTACK_HOST_GPU=ordered|shuffled|parallel`):

| Kip | Düğümler | Bir düğümün blokları | Bir fazın thread'leri | Yakaladığı |
|---|---|---|---|---|
| `ordered` | Tanım sırası | 0, 1, 2 … | 0, 1, 2 … | Mantık hatası; en hızlısı |
| `shuffled` | Kenarların izin verdiği rastgele sıra (tohumlu) | Rastgele sıra (tohumlu) | Rastgele sıra (tohumlu) | Sıraya bağlı sonuç: eksik kenar, faz içi okuma-yazma bağı, bloklar arası bağ. İki tohumla koşar, sonuçlar eşit olmalıdır |
| `parallel` | Aralarında yol olmayanlar **aynı anda**, ayrı OS thread'lerinde | **Aynı anda**: 4 OS thread'ine tohumlu rastgele dağıtılır | 4 OS thread'ine tohumlu rastgele dağıtılır | `tsan` ile: atomiksiz XOR ve toplama, eksik kenar, eksik atomik, komşu blokların aynı bayta yazması. Sıralı ve karışık kipler bunları **yakalayamaz**: sonuç doğru çıkabilir. Aynı OS thread'ine düşen ikilinin yarışı görülmez; bu yüzden en az iki tohumla koşar |

Denemede (ölçüm A.6) `parallel` + TSan, atomiksiz XOR'u, eksik `grid_clear` kenarını ve komşu bloğun baytına taşan yazmayı bildirdi, doğru eşlerinde uyarı vermedi; sıralı koşu atomiksiz XOR'u ve taşmayı geçirdi. Yarış yalnızca sınanan girdi o yolu çalıştırırsa bulunur; bu yüzden 4.3'teki bellek bildirimi denetimi ayrıca gerekir.

| Sınanan | Dizüstü, `HOST` | Dizüstü, `nvcc-check` | Yalnız aygıt |
|---|---|---|---|
| L1–L2 sözleşmesi, HARQ kayıtları, geç istek, Stop, iptal, örnek sahipliği (`phy.md` 8.2) | Evet; `asan`, `tsan` | — | Yineleme |
| Çekirdek sonuçları, bit düzeyi: CRC, LDPC, rate matching, karıştırma, Polar | Evet: `CpuL1` skaler eşiyle eşitlik; tüm Z_c, iki BG | — | Yineleme |
| Çekirdek sonuçları, kayan nokta: FFT, kestirim, eşitleme | Evet: göreli hata ≤ 10⁻⁵; LLR farkı ≤ 1; `cs16` farkı ≤ 1 | — | Aynı sınırlar |
| Eksik kenar | Bellek bildirimi denetimi (4.3), `shuffled`, `parallel` + `tsan` | — | — |
| Faz içi ve bloklar arası veri yarışı | `parallel` + `tsan`: bloklar ve faz thread'leri eş zamanlı | — | — |
| Ortak yineleme planı, süre sınırı, iptal nedeni | Evet, sanal zamanda (aşağıda) | — | Ölçülen sürelerle (O-5, O-10) |
| Shared ve yazmaç sınırları (4.6) | `sizeof(Shared)` için `static_assert` | `nvcc -Xptxas -v` çıktısı betikle denetlenir | — |
| CUDA söz dizimi, `sm_87` kod üretimi, komut sayısı | — | Evet | Evet |
| `nvcc`'nin ürettiği kodun doğruluğu; sarmalayıcıdaki `__syncthreads()` ve `cuda::atomic_ref` | — | — | Evet (O-10) |
| CPU–GPU bellek tutarlılığı, kayıtlı bellek, posta kutusu sırası | — | — | Evet (O-1, O-2) |
| Başlatma gecikmesi, yan yana çalışma, T8 ve tüm süreler, güç, ısı | — | — | Evet |

**Konak hızından bağımsızlık.** Yineleme sınırı tahmini süreden hesaplanır (4.7); konakta ölçülen süre kullanılsaydı test sonucu makinenin hızına ve yüküne bağlı olurdu.

| Konu | Kural |
|---|---|
| Süreler | `HostRuntime::calibrate()` ölçmez; testin verdiği `GraphTimes`'ı döndürür. Çizgelerin sanal bitişi de aynı tablodan hesaplanır. `ldpc_dec`'in her yinelemesi kendi sanal başlangıç anında yürütülür ve `UlControl`'u o andaki değeriyle okur; sonradan yükselen sınır ve iptal böyle sınanır |
| Saat | `SlotClock` `stepped` kiptedir (`platform.md` 4.10). t_son ve beklenen bitiş sanal zamandadır; çekirdek gövdesinin konakta ne kadar sürdüğü sonuca girmez |
| Bit eşitliği ve BLER testleri | Tablo sıfır süre verir; sınır **her zaman 8**'dir. `CpuL1` de aynı testte sınır 8 ile koşar |
| Ortak plan, uçtan uca | Ayrı test: art arda iki UL slotu, 40 MHz, iki slotta 4. iletim (46 satır, 14 CB). Tabloda `G_DL`, `G_UF`, `G_UC` = 50, 40, 43 µs; uyanma 37, d = 150 µs. T8 = 380, 440, 510, 600, 664, 740 ve 800 µs karşılığında beklenen sınır (slot 8 / 9) **8/8, 7/7, 6/6, 5/5, 5/4, 4/4 ve 5/çözülmez**. MCS 20'nin 2. iletimi (45 satır, 10 CB) aynı sonuçları verir. T8'ler sınırın değiştiği noktalardan (6.2) uzak seçilmiştir |
| Planın yenilenmesi | Ayrı test, T8 = 664 µs, iki 4. iletim: slot 9'un isteği yok → slot 8 7; istek T(9)'dan sonra gelir → aynı, slot 9 `NotProcessed`; slot 9'un örnekleri kayıp → slot 8 sürerken 5'ten 7'ye çıkar; slot 8 3. yinelemede tutar → slot 9 sürerken 4'ten 6'ya, 2. yinelemede tutar → 7'ye çıkar; slot 8'de 150 µs geç uyanma → 4/4 |
| Plan işlevi (`phy.md` 8.2), GPU süre ölçütüyle | Birim test, GPU'suz: rastgele yük (iki slot, 1–4 TB, 1.–4. iletim), T8 300–1600 µs. (4…8)² sınırın tümü taranır: iki slot 4 yinelemeyle sığıyorsa bütün TB'ler kabul edilir, en düşük sınır taramanınkine eşittir ve hiçbir iş tek başına daha yükseltilemez |
| Süre sınırı ve iptal nedeni | Ayrı test: çizge, tabloda verilenden geç bitirilir. t_son'da kesilen TB `deadline_hit` ile, `harq_release` veya Stop'la kesilen `NotProcessed` ile bildirilir; ikisi aynı işte birlikte sınanır. `Released` ile kapanan örnek yeniden alınınca yeni TB olağan sonuçla bildirilir |

CI: `HOST` + `asan`/`tsan` (`ubuntu-22.04`) ve NEON testleri `platform.md` 7.4'teki aarch64 işinde yerel olarak koşar. `aarch64-cross` + qemu dizüstü içindir. `nvcc-check` yalnızca dizüstünde koşar.

`shuffled` ve `parallel` koşuların tohumu `GSTACK_HOST_GPU_SEED` ortam değişkenindedir; `HostRuntime` onu okur. Testler iki tohumla kaydedilir.

### 7.4 Kurulacak paketler

Hiçbiri kurulmadı. Dizüstünde `g++-aarch64-linux-gnu` 11.2 ve `qemu-user-static` 6.2 kuruludur (ölçüm A.2).

| Makine | Paket | Sürüm | Ne için |
|---|---|---|---|
| Dizüstü | `cuda-nvcc-13-2`, `cuda-cudart-dev-13-2` (NVIDIA `ubuntu2204` x86_64 deposu) | 13.2.86-1 | `nvcc-check`; 31 MB + 1,4 MB indirme ve bağımlılıkları |
| Aygıt | `nvidia-cuda-dev` | 7.2.2-b56 | CUDA 13.2.2 |
| Aygıt | `build-essential`, `cmake`, `ninja-build`, `ccache` | 2.2 | Derleme |
| Aygıt | 2.2'deki kitaplıkların `-dev` paketleri; Ettus PPA | 2.2 | gStack |
| Aygıt | `libmnl-dev`, `libxml2-dev`, `bison`, `flex`, `pkgconf`, `libssl-dev` | 2.2 | Kamailio (`scripts/ims/build_kamailio.sh`) |
| Aygıt | `bc`, `flex`, `bison`, `zstd`, `git` | Ubuntu 24.04 | `esp4` modülü (2.4) |
| Aygıt | `rt-tests`, `stress-ng`, `trace-cmd` | 2.2 | Ölçüm |
| Aygıt, gerekirse | 2.5'teki RT çekirdek paketleri | 6.8.12-rt-tegra-39.2.2 | O-7 |

---

## 8. Tüm sistemin Orin NX'te tek başına çalışması

gNB, çekirdek ağ, IMS sunucusu ve veritabanı aynı aygıttadır; dizüstü gerekmez.

**Bellek** (16 GB, CPU ve GPU ortak):

| Kalem | Boy | Dayanak |
|---|---|---|
| UL yumuşak tamponlar (GPU) | 187 MB | hesap: (16 · 32 + 16) · 354 816 B |
| Çizge örnekleri: ızgara, kanal, LLR (GPU) | < 5 MB | hesap: 4 · (2 · 142 KB + 142 KB + 122 KB) + tablolar |
| `tb_ul`, `tb_dl` | 22 MB | `phy.md` 6.1, `ran-protocols.md` 9.1 |
| Paket havuzları | 66 MB | `ran-protocols.md` 9.1 toplamı |
| IQ halkaları | 3,7 MB | hesap: 2 · 20 · 92 160 B |
| İzleme halkaları | 160 MB | hesap: ~10 thread · 16 MB (`platform.md` 4.6) |
| CUDA çalışma zamanı ve sürücü | 0,5 GB | varsayım |
| İşletim sistemi, grafik oturumsuz | 1,5 GB | varsayım |
| Kamailio, veritabanı, çekirdek ağ | 0,5 GB | varsayım; P-CSCF dizüstünde 69 MB (`ims.md` 6.3) |
| **Toplam** | **≈ 3 GB** | %19 |

- Takas alanı kapatılır; süreç `mlockall` kullanır. Aşırı bellek ayırma aygıtı yeniden başlatabilir ([L4T-RN] 5699079); tüm ayırmalar açılıştadır.

**İşlemci:** CPU 2–7 6.1'dedir; hiçbiri hesapta %60'ı aşmaz. CPU 0–1'e düşenler:

| Yük | Pay (iki CPU'nun toplamı %200) | Dayanak |
|---|---|---|
| `ran-cp`, `core-ctrl`, IMS sunucusu, günlük, metrik | %5 | `platform.md` 2.4 varsayımı |
| İşletim sistemi, ağ ve GPU kesmeleri | ölçülecek | — |

Ses GPU'ya veya CPU'ya ek çözme yükü getirmez: ağ sesi çözmez, RTP UPF içinde anahtarlanır (`ims.md` 1.3, 3.4).

**Ağ:**

| İşlev | Çekirdek desteği (2.3) | Yapılacak |
|---|---|---|
| N2 (SCTP, `lo`) | Modül | `modprobe sctp` |
| N3 (UDP, `lo`) | — | Yok |
| N6 (`gstun0` + NAT) | TUN yerleşik; nftables, `masquerade` modül | Yok |
| IMS SIP ve IPsec (`gstun1`) | XFRM var, **`esp4` ve `seqiv` yok** | 2.4 derlemesi; `esp4` olmadan telefon IMS'e kaydolamaz. `seqiv` yalnız AES-GCM ve GMAC SA'ları içindir |
| Dış bağlantı | GbE | — |

Ses, SMS ve IMS kaydı `esp4` kurulmadan sınanamaz; veri hizmeti bundan etkilenmez.

---

## 9. Diğer belgelerde değişmesi gerekenler

İstenen değişikliklerden şunlar kapandı (2026-12-23): UL slotu başına CB sınırı `cell.ul_max_cb_per_slot` (`ran-protocols.md` 2.4; varsayılan 14, Orin NX'te gerekirse 8); `dl_budget_us()` üst sınırı 280 (`phy.md` 6.4, 6.5), etkin satır kümesi ve `ldpc/row_set.h` (`phy.md` 4.1), `power` anahtarı ve `gpu_instance_busy` (`platform.md` 2.8, 4.5, 4.9); `tb_dl` ve `tb_ul` belleğinin yeri (`ran-protocols.md` 9.1); ortak yineleme planı (`phy.md` 4.1, 5.4); deneme SA'sı ve Docker varsayımı (`core-network.md` 6.7); Orin NX'te `esp4` ve `seqiv` (`ims.md` 2.4), derleme ölçümünün mimarisi (`ims.md` 6.2). Açık istek kalmadı.

---

## 10. Açık noktalar

### Kullanıcı kararı gerekenler

| # | Konu | Belgedeki varsayım |
|---|---|---|
| N1 | Orin NX hangi taşıyıcı kartta? 40 W için 8–20 V modül girişi ve uygun soğutucu gerekir. NVIDIA geliştirme kiti taşıyıcısı 40 W'ı desteklemez; onunla hedef 20 MHz'tir (1.4) | 40 W destekleyen taşıyıcı |
| N2 | Dizüstüne `nvcc` (`cuda-nvcc-13-2`, `cuda-cudart-dev-13-2`) kurulsun mu? Kurulmazsa CUDA dosyaları ilk kez aygıtta derlenir | Kurulur |
| N3 | Aygıtın JetPack 7.2.2 ile yeniden yazılması ve `esp4` modülünün derlenmesi (root gerekir) | Evet |
| N4 | Aygıt ne zaman bağlanabilir? O-2 ve O-5, tasarımın iki temel varsayımını sınar | — |

### Doğrulanamadı

- Doğrulanamadı: **40 MHz'in ağır yükte sığdığı** ve Orin NX'teki her süre. Çizge başlatma ve düğüm geçiş maliyeti, LDPC verimi (η), `G_DL`, `G_UF`, `G_UC` ve Polar SCL süreleri varsayımdır.
- Doğrulanamadı: Paketli gövdenin GPU komut sayısı ve 96 thread'le (3 warp) alabileceği verim; 30,8 komut konakta sayıldı, `nvcc` çıktısı değildir.
- Doğrulanamadı: Yineleme sınırı 8'in altına indiğinde MCS 17–26'nın 2. iletimindeki BLER; ölçüm yalnız 28 satırlık kümededir (`phy.md` 5.3). O-10 ölçer.
- Doğrulanamadı: t_son'daki 150 µs'lik uyanma payının, aynı CPU'daki daha yüksek öncelikli `l1-dl`'nin işini de (slot başına 82 µs, 6.1) kapsadığı; O-7 ölçer.
- Doğrulanamadı: `ldpc_dec`'in her yinelemede sabitlenmiş bellekten okuduğu `UlControl` sözcüğünün gecikmesi; T8 bu okumayla birlikte ölçülür (O-5).
- Doğrulanamadı: Yarısı boş hafif dalgada blokların SM'lere birer birer dağıldığı; ≤ 8 CB'lik yük bu yüzden ağır ızgarayı kullanır (4.5).
- Doğrulanamadı: Sionna-RK'nin DGX Spark ölçümünün Orin NX'teki karşılığı; ölçekleme yalnız çekirdek sayısı · saat ve bellek bant genişliğiyledir.
- Doğrulanamadı: LDPC gövdelerinde CRC ile durma, 4'ün katı olmayan Z_c'ler ve kalan kaydırma kümeleri; taslaklar sınamadı.
- Doğrulanamadı: LDPC çalışırken DL çekirdeklerinin aynı SM'lere yerleşip eşzamanlı çalıştığı; NVIDIA belgeleri bunu olanaklı sayar, garanti etmez (O-4).
- Doğrulanamadı: `cudaHostRegister`'ın 2 MB sayfalı bölgeyi kabul ettiği ve `mlockall` ile birlikte çalıştığı.
- Doğrulanamadı: Orin NX'te AES ve PMULL'un açık olduğu; kaynak Orin Nano'dandır, işlemci seçimlik uzantı olarak tanımlar.
- Doğrulanamadı: Çekirdek başına önbellek boylarının Orin NX'te AGX Orin ile aynı olduğu; toplamlar uyumludur.
- Doğrulanamadı: Güncel Orin NX veri sayfası (DS-10712-001 v1.7) açılamadı; 1.1 tablosu 2022 tarihli kısa belgedendir.
- Doğrulanamadı: Modülün 40 W için 8–20 V giriş istediği yalnızca NVIDIA forumundaki yanıta dayanır.
- Doğrulanamadı: Yayımlanan çekirdek paketlerinin (`nvidia-l4t-kernel`, `nvidia-l4t-rt-kernel`) gerçek yapılandırması; 2.3 kaynak ağacındaki `defconfig` ve `Kconfig`'ten çıkarıldı. `generic_rt_build.sh`'ın tamamı ve RT paketinin yapılandırması okunamadı.
- Doğrulanamadı: 2.4'teki yalnız modül derlemesinin yayımlanan çekirdeğe yüklendiği; denenmedi.
- Doğrulanamadı: Kamailio'nun sabit commit'inin arm64'te derlendiği; kaynağı ve yayımlanmış arm64 paketi incelendi, derlenmedi.
- Doğrulanamadı: RT çekirdek paketinde CUDA'nın 39.2.2 ile çalıştığı ve başlatma gecikmesi.
- Doğrulanamadı: Tegra xHCI'de kesme sayısı ve CPU 2 yükü; birleştirme olmadığı kaynak koddan çıkarıldı.
- Doğrulanamadı: UHD 4.11 ve B206mini-i'nin Tegra xHCI ile 46,08 MS/s çift yönde kayıpsız çalıştığı.
- Doğrulanamadı: A78AE'nin MAC, RLC, PDCP ve UPF'deki hızı; 6.1'deki paylar x86 E çekirdek çevrimlerinden taşındı.
- Doğrulanamadı: NEON çekirdeklerinin çevrimi; AVX2'nin 2 katı varsayıldı.
- Doğrulanamadı: CUDA sürücüsünün, işletim sisteminin ve IMS sunucusunun bellek kullanımı.
- Doğrulanamadı: ISO'nun P3768 + Orin NX'te hangi güç yapılandırmasını yazdığı ([JP] yalnız Orin Nano kitini söyler).
- Doğrulanamadı: [LAUNCH], [GRAPH-ORIN], [NX-SYNC], [DEP], [EMC] forum ölçümleridir; koşulları bu tasarımla aynı değildir. [DECODEX] değeri şekilden okunmuştur.

---

## 11. Kaynaklar

| Kısaltma | Kaynak |
|---|---|
| NX-DS | NVIDIA Jetson Orin NX Series, Datasheet, Nisan 2022: https://openzeka.com/wp-content/uploads/2022/03/Jetson-Orin-NX-Module-Series-Datasheet.pdf |
| AGX-TB | NVIDIA Jetson AGX Orin Series Technical Brief: https://nvidia.com/content/dam/en-zz/Solutions/gtcf21/jetson-orin/nvidia-jetson-agx-orin-technical-brief.pdf |
| CARRIER | Jetson Orin Nano Developer Kit Carrier Board Specification, SP-11324-001 v1.3, Aralık 2024: https://developer.nvidia.com/downloads/assets/embedded/secure/jetson/orin_nano/docs/jetson_orin_nano_devkit_carrier_board_specification_sp.pdf |
| NX-HV | NVIDIA forumu, Orin NX 40 W için modül girişi: https://forums.developer.nvidia.com/t/jetpack-6-2-support-maxn-super-for-8-20v-input-to-module-could-be-5v-8a-input-to-meet-maxn-super-40w-for-nx-module/322739 |
| A78AE | Arm Cortex-A78AE Core Technical Reference Manual, r0p1, 101779_0001_06: https://documentation-service.arm.com/static/5fb7c9cdca04df4095c1d5e4 |
| WOLF | wolfSSL, Jetson Orin Nano ölçümü ve CPU özellik listesi: https://www.wolfssl.com/post-quantum-tls-at-the-edge-wolfssl-on-nvidia-jetson-orin/ |
| JP | JetPack 7.2.2: https://developer.nvidia.com/embedded/jetpack/downloads/archive-7.2.2 |
| L4T-RN | Jetson Linux Release Notes 39.2.2, RN_10698, Ekim 2026: https://docs.nvidia.com/jetson/archives/r39.2.2/ReleaseNotes/Jetson_Linux_Release_Notes_r39.2.2.pdf |
| DG-PWR | Jetson Linux Developer Guide r39.2, Orin güç ve ısı: https://docs.nvidia.com/jetson/archives/r39.2/DeveloperGuide/SD/PlatformPowerAndPerformance/JetsonOrinNanoSeriesJetsonOrinNxSeriesAndJetsonAgxOrinSeries.html |
| DG-RT | Jetson Linux Developer Guide r39.2, gerçek zamanlı çekirdek: https://docs.nvidia.com/jetson/archives/r39.2/DeveloperGuide/SD/Kernel/RealTimeKernel.html |
| DG-KRN | Jetson Linux Developer Guide r39.2, çekirdek derleme: https://docs.nvidia.com/jetson/archives/r39.2/DeveloperGuide/SD/Kernel/KernelCustomization.html |
| L4T-SRC | Jetson Linux çekirdek kaynağı, etiket `jetson_39.2.2_GA`: https://gitlab.com/nvidia/nv-tegra/3rdparty/canonical/linux-noble (`arch/arm64/configs/defconfig`, `net/*/Kconfig`, `net/xfrm/Kconfig`, `crypto/Kconfig`, `kernel/Kconfig.*`, `drivers/usb/host/xhci-*.c`) |
| L4T-REPO | NVIDIA Jetson apt deposu, r39.2 paket dizinleri: https://repo.download.nvidia.com/jetson/common, https://repo.download.nvidia.com/jetson/rt-kernel |
| L4T-BOOT | NVIDIA forumu, 7.2'de değiştirilmiş `defconfig` ile açılış hatası: https://forums.developer.nvidia.com/t/jetpack-7-2-custom-defconfig-compilation-causes-boot-failure-on-orin-thor-kernel-noble/373089 |
| RT-801 | NVIDIA forumu, kaynaktan RT çekirdekte CUDA hatası: https://forums.developer.nvidia.com/t/cuda-error-801-with-rt-kernel-nvbuild-sh-r-on-jetpack-6-2-2-expected-behavior/374926 |
| SRK-KRN | Sionna Research Kit, özel çekirdek belgesi: https://nvlabs.github.io/sionna/rk/setup/kernel.html |
| HOLO | NVIDIA Holoscan SDK, JetPack ayarları: https://docs.nvidia.com/holoscan/sdk-user-guide/4-4/setup/additional-setup/optimizing-jet-pack |
| UBU | Ubuntu arşivi sürüm sorgusu (`noble`, `noble-updates`, arm64): https://people.canonical.com/~ubuntu-archive/madison.cgi ; Ettus PPA: https://launchpad.net/~ettusresearch/+archive/ubuntu/uhd |
| KAM-SRC | Kamailio, commit `45d57b250b00c33aa430fafda6908da32beabe41`: https://github.com/kamailio/kamailio (`CMakeLists.txt`, `cmake/defs.cmake`, `cmake/lock_methods.cmake`, `src/core/atomic_ops.h`, modüllerin `CMakeLists.txt`'i); arm64 paket dizini: https://deb.kamailio.org/kamailio61/dists/noble/ |
| UHD-NEON | UHD v4.11.0.0, `host/lib/convert/convert_with_neon.cpp`, `CMakeLists.txt`: https://github.com/EttusResearch/uhd/tree/v4.11.0.0/host/lib/convert |
| CUDA-TEGRA | CUDA for Tegra, 13.2.2: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-for-tegra-appnote/index.html |
| CUDA-PG | CUDA Programming Guide 13.2.2, eşzamansız çalışma ve konak programlama: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-programming-guide/02-basics/asynchronous-execution.html , https://docs.nvidia.com/cuda/archive/13.2.2/cuda-programming-guide/03-advanced/advanced-host-programming.html |
| CUDA-GR | CUDA Programming Guide 13.2.2, çizgeler: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-programming-guide/04-special-topics/cuda-graphs.html |
| CUDA-GC | CUDA Programming Guide 13.2.2, green context: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-programming-guide/04-special-topics/green-contexts.html |
| CUDA-PDL | CUDA Programming Guide 13.2.2, programlı bağımlı başlatma: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-programming-guide/04-special-topics/programmatic-dependent-launch.html |
| CUDA-CC | CUDA Programming Guide 13.2.2, hesap yetenekleri: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-programming-guide/05-appendices/compute-capabilities.html |
| CUDA-ENV | CUDA Programming Guide 13.2.2, ortam değişkenleri: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-programming-guide/05-appendices/environment-variables.html |
| CUDA-INST | CUDA Installation Guide for Linux 13.2.2: https://docs.nvidia.com/cuda/archive/13.2.2/cuda-installation-guide-linux/index.html |
| CUDA-REPO | NVIDIA CUDA apt dizinleri: https://developer.download.nvidia.com/compute/cuda/repos/ubuntu2204/ , https://developer.download.nvidia.com/compute/cuda/repos/ubuntu2404/ (`cross-linux-aarch64`, `x86_64`) |
| CUDA-GPU | CUDA destekli GPU'lar: https://developer.nvidia.com/cuda/gpus |
| CUFFT | cuFFT 13.2.2, plan kurulumu: https://docs.nvidia.com/cuda/archive/13.2.2/cufft/index.html |
| AERIAL | NVIDIA Aerial CUDA-Accelerated RAN 26-2, cuPHY bileşenleri: https://docs.nvidia.com/aerial/cuda-accelerated-ran/26-2/cubb/cuphy_developer_guide/cuphy_components.html |
| LAUNCH | NVIDIA forumu, AGX Orin başlatma gecikmesi (11 Nisan 2025 iletisi): https://forums.developer.nvidia.com/t/jetson-agx-orin-kernel-launch-is-frequently-delayed-after-kernel-launch/328758 |
| NX-SYNC | NVIDIA forumu, Orin NX'te eşitlemeli başlatma: https://forums.developer.nvidia.com/t/very-long-kernel-launch-overhead-on-jetson-orin-nx/307370 |
| DEP | NVIDIA forumu, bağımlı çekirdek geçişi: https://forums.developer.nvidia.com/t/kernel-switch-latency-successive-kernels-switch-latency/309504 |
| EMC | NVIDIA forumu, 1 s'lik bellek duraklaması: https://forums.developer.nvidia.com/t/orin-nano-20-us-memory-stall-on-1-s-bpmp-emc-tick-can-it-be-disabled/388067 |
| GRAPH-ORIN | NVIDIA forumu, AGX Orin'de çizge başlatma süresi (29 Ekim 2024 iletisi): https://forums.developer.nvidia.com/t/orin-cuda-graph-latency-is-too-long/309359 |
| GRAPH-CT | NVIDIA, Constant Time Launch for Straight-Line CUDA Graphs, 11 Eylül 2024: https://developer.nvidia.com/blog/constant-time-launch-for-straight-line-cuda-graphs-and-other-performance-enhancements/ |
| SRK-LDPC | Sionna Research Kit, LDPC çözücü belgesi, "Reducing the Latency": https://github.com/NVlabs/sionna-rk/blob/main/plugins/ldpc_srk_cuda/doc/ldpc_cuda.rst . DGX Spark'ın GPU'su 6144 çekirdek, 273 GB/s: https://docs.nvidia.com/dgx/dgx-spark/hardware.html ; 2,4 GHz: GB10 Superchip Whitepaper WP-12718-001, Tablo 4, https://www.nvidia.com/content/dam/en-zz/Solutions/dgx-spark/nvidia-gb10-superchip-whitepaper.pdf |
| DECODEX | Qi ve ark., DecodeX, arXiv 2511.02952v1 (Jetson ölçümü Sionna-RK v1.2.1 ile): https://arxiv.org/abs/2511.02952 |
| SNOW3G | ETSI/SAGE, UEA2 & UIA2 Document 2, v1.1: https://www.gsma.com/aboutus/wp-content/uploads/2014/12/snow3gspec.pdf |
| TS211 | 3GPP TS 38.211 V17.11.0: https://www.etsi.org/deliver/etsi_ts/138200_138299/138211/17.11.00_60/ts_138211v171100p.pdf |
| TS212 | 3GPP TS 38.212 V17.13.0: https://www.etsi.org/deliver/etsi_ts/138200_138299/138212/17.13.00_60/ts_138212v171300p.pdf |

---

## Ek A. Dizüstünde yapılan ölçümler (2026-12-23)

Hiçbiri Orin NX süresi değildir. Deneme kaynakları depoda değildir; kalıcı karşılıkları `/tests/phy`'dedir.

| # | Ne | Komut / yöntem | Sonuç |
|---|---|---|---|
| A.1 | LDPC gövdelerinin eşitliği ve işlem sayısı | *Tek şeritli ↔ AVX2 taslağı*: `g++ -std=c++20 -O2 -march=x86-64-v3 blockkernel.cpp && ./blockkernel`; BG1, Z_c = 384; 4, 27, 46 satır; LLR genliği 8, 40, 127; bileşim başına 60 CB. *4 şeritli ↔ skaler*: `g++ -std=c++20 -O2 swar.cpp && ./swar`; BG1 ve BG2; Z_c = 12, 24, 48, 96, 192, 384; üç satır sayısı, üç genlik, bileşim başına 12 CB; iki mesaj biçimi. İkisinde de sabit tohum, 8 yineleme, faz içinde rastgele thread sırası, CRC'siz | 9 884 160 (etkin sütunlar) ve 13 118 112 APP, fark 0. Kenar mesajı başına komut (46 satır, BG1; gövdenin komut bağımlılık çizgesi tek tek sayılarak, adres hesabı dahil / hariç): sıkıştırılmış 30,8 / 30,1, açık 25,3 / 24,5. Aynı çizge, 3 warp ve 4 zamanlayıcıyla, ALU gecikmesi 2–4, shared gecikmesi 12–30 çevrim varsayılarak çizelgelenince η 0,67–0,74, T8 270–295 µs. aarch64'te çalıştırılan komut (`aarch64-linux-gnu-g++ -O2 -mcpu=cortex-a78ae -static`; `qemu-aarch64-static -singlestep -d exec,nochain`, 0 ve 1 yinelemenin farkı, 316 · 16 mesaj): tek şeritli 73,3, 4 şeritli 47,6; oran 1,54. BG1 satır dereceleri: ilk 4 satır 19, kalanlar en çok 10 |
| A.2 | arm64 çapraz derleme ve qemu | `aarch64-linux-gnu-g++ -std=c++20 -O2 -march=armv8.2-a+crypto+dotprod+fp16 -mtune=cortex-a78ae -static neon.cpp`; `qemu-aarch64-static ./neon`; g++ 11.4.0, qemu 6.2.0 | AES-128 (FIPS-197 Ek B), PMULL, SDOT, doymalı toplama doğru; `-mcpu=cortex-a78ae` tanınır; `vmmlaq_s32` (I8MM) bu işlemci için derlenmez |
| A.3 | GPU | `lspci \| grep -i -E 'vga\|3d'` | Yalnızca Intel; NVIDIA aygıtı yok |
| A.4 | 3.2, 4.5, 4.6, 4.10, 6.2 | Zaman adımlı Python hesabı, 6.1 girdileri, 4.7'nin iş başına t_son'u ve ortak planı; `G_LD` türlerinin 560 yük bileşimiyle taranması; ölçüm değildir | O bölümlerdeki tablolar |
| A.5 | Çizelge ve erken durma | `g++ -std=c++20 -O3 -march=x86-64-v3 es.cpp && ./es`; BG1, Z_c = 384, BPSK + AWGN, tümü sıfır kod sözcüğü, LLR · 4, RV başına 24·Z_c bit, nokta başına 300 CB. Durma ölçütü: bilgi bitleri doğru | BLER, katmanlı 8 / flooding 8, 12, 16 yineleme: RV 0, 7,0 dB: 0,087 / 0,980, 0,443, 0,107; 7,5 dB: 0 / 0,167, 0, 0; RV 0 + 2, 1,5 dB: 0 / 0,917, 0, 0. Katmanlı ortalama yineleme (sınır 8): RV 0'da 7,0 / 7,5 / 8,0 dB'de 6,3 / 3,9 / 3,0; RV 0 + 2'de 1,5 / 2,0 dB'de 5,7 / 4,5; dört RV'de 0,5–1,0 dB'de 3,0–2,9 |
| A.6 | Yarış ve eksik kenar denetimi | `g++ -std=c++20 -O1 -fsanitize=thread`, `setarch -R`; 4 OS thread'i | Atomiksiz XOR: sıralı koşuda uyarı yok, eş zamanlı koşuda TSan uyarısı; atomik XOR: uyarı yok. Eksik kenar (sıfırlama ile eşleme eş zamanlı, döngüyle yazma): uyarı var, iki başlatma sırasından birinde 100 RE'nin 100'ü kayboldu; kenar varken uyarı yok. Sıfırlama `memset` ile yazılınca aynı yarış bildirilmedi. Bloklar arası (8 CB, 4 OS thread'i, CB aralığı 3 bayt taşınca): sıralı koşuda uyarı yok, eş zamanlı koşuda TSan uyarısı; taşma yokken uyarı yok. Bellek bildirimi denetimi (Python, 4.3 ve 4.4'ün düğümleri, ardışık iki UL örneği): yalnızca "ayrık" işaretli çiftler bulundu; `ctrl_encode` → `ctrl_map` kenarı silinince yalnız yazma-yazma denetimi hatayı görmedi, okuma da sayılınca gördü |
| A.7 | MCS ve iletime göre LDPC yükü | Python; `phy.md` 5.2'deki TBS ve bölütleme formülleri, MCS tablo 2, tüm PRB'ler, RV 0, 2, 3, 1 | 40 MHz kenar/yineleme: MCS 27 ilk iletim 408 576, MCS 20 ilk iletim 552 960 (en ağır), 2. iletim en çok 1 198 080 (MCS 20: 10 CB, 45 satır, 312 kenar; MCS 27: 1 085 952), 3. 1 333 248, 4. 1 698 816. 2. iletimde MCS 17–26: 9–13 CB, 30–45 satır, 214–312 kenar. 20 MHz, 2. iletim en çok 589 440 (MCS 20: 5 CB, 44 satır) |
| A.8 | Ortak yineleme planı (4.7) | Olay adımlı Python benzetimi, 6.1 girdileri; ölçüm değildir. (a) 40 ve 20 MHz'te 6 yük sınıfının (6.2) her slot çifti, T8 300–1600 µs, 20 µs adım: 4752 durum, (4…8)² taramasıyla karşılaştırma. (b) Slot başına 1–4 TB, rastgele: 3000 durum. (c) Uçtan uca yürütme: slot başına d 0–150, uyanma 37–150 µs, slot 8'in CB'leri 2, 3 veya 5. yinelemede ya da hiç tutmaz, sınır sürerken yükselir: iki slotun 4 yinelemeyle sığdığı 9787 durum. | (a) 3891 durumda iki slot 4 yinelemeyle sığar; hepsinde bütün TB'ler çözülür ve en düşük sınır taramanınkine eşittir. İş başına kural bunların 528'inde bir TB'yi düşürür, 498'inde daha düşük bir en düşük sınır verir. (b) Gereksiz düşen TB 0. (c) Düşen TB 0. u + 1'in geleceği an 37 µs uyanma ve d = 150 ile öngörülseydi 5 durumda TB düşerdi; en erken an bu yüzden seçildi |
