# gStack

5G NR SA baz istasyonu (gNB) ve 5G çekirdek ağı. Amaç: gerçek bir telefonun kendi hücremize bağlanması, internete çıkması ve sesli arama (VoNR) yapması.

**Durum (2026-12-23): geliştirme sürüyor.** Tasarım belgeleri yazıldı; derleme iskeleti ve ortak kütüphane (`src/common`) yazılıyor. Çalışan bir baz istasyonu veya çekirdek ağ henüz yok.

## Hedef

| Konu | Karar |
|---|---|
| Hücre | n78, 30 kHz, TDD, 1 TX + 1 RX; önce 20 MHz, sonra 40 MHz |
| Radyo | USRP B206mini-i |
| Birinci makine | x86-64 dizüstü (i7-1355U), Ubuntu 22.04; L1 CPU'da (AVX2) |
| İkinci makine | Jetson Orin NX 16 GB; L1 GPU'da (CUDA) |
| Dil | C++20, g++ 11.4, CMake 3.22 |
| Bizim yazacağımız | L1, MAC, RLC, PDCP, SDAP, RRC, NGAP; AMF, SMF, UPF, AUSF, UDM/HSS, PCF |
| Hazır kullanılacak | Genel kütüphaneler (UHD, FFTW, OpenSSL, SQLite, asn1c, …) ve IMS sunucusu Kamailio |

Diğer açık 5G projelerinden kod alınmaz; yalnızca birlikte çalışma testinde karşı uç olarak kullanılırlar.

## Belgeler

| Belge | İçerik |
|---|---|
| [docs/architecture.md](docs/architecture.md) | Bütün resim; buradan başlanır |
| [docs/platform.md](docs/platform.md) | SDR, gerçek zaman, ortak kütüphane, derleme, test, kod standardı |
| [docs/phy.md](docs/phy.md) | Fiziksel katman ve L1–L2 arayüzü |
| [docs/ran-protocols.md](docs/ran-protocols.md) | MAC, RLC, PDCP, SDAP, RRC, NGAP, GTP-U |
| [docs/core-network.md](docs/core-network.md) | Çekirdek ağ |
| [docs/ims.md](docs/ims.md) | IMS ve VoNR |
| [docs/orin-nx.md](docs/orin-nx.md) | Orin NX ve GPU'daki L1 |
| [plan/roadmap.md](plan/roadmap.md) | Aşamalar, bitiş ölçütleri, kullanıcıyla yapılacaklar |
| [plan/work-packages.md](plan/work-packages.md) | Kodlama iş paketleri |

## Dizinler

| Dizin | İçerik | Durum |
|---|---|---|
| `docs/` | Tasarım belgeleri | Var |
| `plan/` | Yol haritası ve iş paketleri | Var |
| `cmake/`, `scripts/` | Derleme düzeni, geliştirme betikleri | Yazılıyor |
| `src/` | Kaynak kod | Yalnızca `src/common`; yazılıyor |
| `tests/` | Testler, bağımsız referans, test vektörleri | Yazılıyor |

Tam dizin planı: [docs/platform.md](docs/platform.md) 9.
