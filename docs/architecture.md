# gStack Mimarisi

Bütün resim. Sayılar, gerekçeler ve kaynaklar bağlanan bölümlerdedir; burada yinelenmez. Belgeler: [platform.md](platform.md), [phy.md](phy.md), [ran-protocols.md](ran-protocols.md), [core-network.md](core-network.md), [ims.md](ims.md), [orin-nx.md](orin-nx.md).

---

## 1. Süreçler ve dış arayüzler

```
              hava (n78, 30 kHz, TDD)
 telefon <════════════════> B206mini-i
                                 │ USB
                          ┌──────┴───────┐ N2: NGAP/SCTP ┌──────────────┐ Cx, Rx: Diameter ┌────────────┐
                          │  gstack-gnb  ├───────────────┤ gstack-core  ├──────────────────┤  Kamailio  │
                          │  L1 L2 L3    ├───────────────┤ AMF SMF UPF  │                  │ P/I/S-CSCF │
                          └──────────────┘ N3: GTP-U/UDP │ AUSF UDM PCF │                  └─────┬──────┘
                                                         └──┬────────┬──┘                        │
                                         gstun0 (internet)  │        │ gstun1 (ims): SIP, ESP    │
                                         N6: NAT, internet ─┘        └───────────────────────────┘
```

| Süreç | İçerik | Ayrıntı |
|---|---|---|
| `gstack-gnb` | L1, L2, L3, radyo; CU/DU ayrımı yok | [ran-protocols.md](ran-protocols.md) 1, [phy.md](phy.md) 6 |
| `gstack-core` | Bütün NF'ler tek süreçte; SBI ve PFCP yok | [core-network.md](core-network.md) 0.1, 1 |
| Kamailio | Hazır IMS sunucusu: üç ayrı süreç (P-, I-, S-CSCF). Ağ sesi çözmez; RTP iki telefon arasında UPF'den geçer | [ims.md](ims.md) 1.1, 3.4, 6 |

| Arayüz | Uçlar | Ayrıntı |
|---|---|---|
| NR-Uu | Telefon – gNB | [phy.md](phy.md) 1–3, [ran-protocols.md](ran-protocols.md) 6 |
| N1 (N2 içinde), N2 | Telefon – çekirdek, gNB – çekirdek | [core-network.md](core-network.md) 2, [ran-protocols.md](ran-protocols.md) 7.1, 7.2 |
| N3 | gNB – UPF | [ran-protocols.md](ran-protocols.md) 7.3, [core-network.md](core-network.md) 6.4 |
| N6 | UPF – internet | [core-network.md](core-network.md) 6.5–6.7 |
| Cx, Rx | Çekirdek – IMS sunucusu | [ims.md](ims.md) 1.2, 6.5, [core-network.md](core-network.md) 8.2 |

Yardımcı programlar: `gstack-subscriber` (abone kayıtları), `gstack-sim` (yazılım radyo kanalında test UE'si), `gstack-rt-probe`, `gstack-radio-probe`, `gstack-gpu-probe` (ölçüm).

---

## 2. Modüller ve bağımlılık yönü

```
        src/gnb: uygulama, radyo ön ucu, slot tiki              src/core: app
          │              │               │                        │
     src/radio        src/phy         src/ran              amf → ausf → udm → security
     api              api             api ──> phy/api      amf → smf → pcf, upf
     uhd              CpuL1           mac rlc pdcp sdap    amf, smf → nas
     file             CudaL1          rrc ngap gtpu        dia → pcf, udm
     loopback                                                     │
          │              │               │                        │
          └──────────────┴───────────────┴────────────────────────┘
                                     │
   src/common: buffer exec rt log metrics trace config time simd arch asn1 crypto gtpu sctp
```

- Bağımlılık yukarıdan aşağıyadır; `src/common` hiçbir modüle bağlı değildir. CMake hedefleri yönü zorlar.
- Modüller birbirini yalnızca yayımlanan `api` başlıklarından görür. `phy` radyoyu, `radio` slotu, `ran` L1'in türünü bilmez.
- gNB ile çekirdek ayrı süreçtir; paylaştıkları tek kod `src/common`'dır.
- `src/sim` (test UE'si, sahte gNB) yalnızca testtir; hiçbir ürün modülü ona bağlı değildir.

Ayrıntı: [phy.md](phy.md) 7, [ran-protocols.md](ran-protocols.md) 12, [core-network.md](core-network.md) 8, [platform.md](platform.md) 3.5, 6.1, 9.

---

## 3. Thread'ler

| Süreç | Thread | İş | Sınıf |
|---|---|---|---|
| gNB | `usb-evt`, `radio-evt`, `radio-rx`, `radio-tx` | USB olayları, örnek akışı, slot tiki | Gerçek zaman |
| | `l1-dl`, `l1-rx`, `l1-ul`, `l1-worker` | `CpuL1`: DL üretimi; FFT ve PRACH; UL ön ucu; LDPC çözme | Gerçek zaman |
| | `l1-dl`, `l1-ul` | `CudaL1`: GPU'ya iş gönderme ve sonuç alma | Gerçek zaman |
| | `ran-slot` | MAC, RLC | Gerçek zaman |
| | `ran-up` | DRB PDCP, SDAP, GTP-U | Gerçek zaman |
| | `ran-cp` | RRC, SRB PDCP, NGAP, ASN.1 | Normal |
| Çekirdek | `core-upf` | Kullanıcı düzlemi | Gerçek zaman, düşük öncelik |
| | `core-ctrl` | Bütün kontrol NF'leri, SQLite, SCTP | Normal |
| İkisi | `log`, `metrics`, `trace` | Biçimlendirme ve dosya | Normal |

- Thread'ler arası yol SPSC halkadır; LDPC işçilerinin sonucu da işçi başına bir halkayla döner. TB ve paketler başvuru sayacıyla el değiştirir ([phy.md](phy.md) 6.1, [ran-protocols.md](ran-protocols.md) 9, 10.2).
- Slot yolunda kilit, bellek ayırma, sistem çağrısı ve biçimlendirme yoktur; istisnalar [platform.md](platform.md) 8.2'de sayılır.
- CPU, öncelik ve frekans makineye özgü plan dosyasından gelir ([platform.md](platform.md) 2.4, 4.9; [orin-nx.md](orin-nx.md) 6.1).

---

## 4. Veri yolu

**Saat:** `radio-rx`, slot n − 1'in son örneğini alınca tik üretir; bütün gNB bu tikle ilerler ([platform.md](platform.md) 2.5, 2.6).

**DL**, internetten havaya:

```
gstun0 → core-upf: UE'yi bul, QFI, GTP-U → N3 → ran-up: SDAP, PDCP (şifreleme) → dl_sdu
  → ran-slot: RLC, MAC zamanlayıcı → tb_dl + DlSlotRequest → L1: CRC, LDPC, modülasyon, IFFT
  → tx_samples → radio-tx → USB
```

**UL**, havadan internete:

```
USB → radio-rx → rx_samples → L1: FFT, kestirim, LLR, HARQ, LDPC, CRC → tb_ul + Crc, RxData, Uci, Rach
  → ran-slot: MAC, RLC → ul_sdu → ran-up: PDCP (şifre çözme), SDAP, GTP-U → N3
  → core-upf: denetim, QoS → gstun0 → NAT
```

| Konu | Yer |
|---|---|
| Slot çizelgesi, DL ve UL son teslim anları | [platform.md](platform.md) 2.6, [phy.md](phy.md) 5.4, 6.4 |
| HARQ, K1/K2, UL karar tiki | [ran-protocols.md](ran-protocols.md) 2.2, 2.3 |
| Kopya sayısı ve havuzlar | [ran-protocols.md](ran-protocols.md) 9.1–9.3 |
| Kontrol düzlemi: telefonun bağlanma sırası | [ran-protocols.md](ran-protocols.md) 6.3, [core-network.md](core-network.md) 1.3 |
| Ses akışı kurma ve silme | [core-network.md](core-network.md) 1.3, [ims.md](ims.md) 3, [ran-protocols.md](ran-protocols.md) 6.8 |

---

## 5. İki hedef

| | x86 dizüstü | Jetson Orin NX 16 GB |
|---|---|---|
| İşlemci | i7-1355U, AVX2 | 8 × Cortex-A78AE, NEON; Ampere GPU |
| L1 | `CpuL1` | `CudaL1`: L1'in tamamı GPU'da. `CpuL1` (NEON), GPU'suz 20 MHz yedeğidir |
| L2, L3, çekirdek ağ, IMS, UHD | CPU | CPU, aynı kaynak kod |
| Seçim | `l1_backend: cpu` | `l1_backend: cuda` |
| Ayrıntı | [phy.md](phy.md) 5, [platform.md](platform.md) 2 | [orin-nx.md](orin-nx.md) |

- Arka uç sınırı, L1–L2 mesaj arayüzünün hemen arkasıdır ([phy.md](phy.md) 6.5). L2 hangi L1'in çalıştığını bilmez; ikisi aynı test programından, aynı vektörlerle geçer ([phy.md](phy.md) 8.2).
- CUDA kodu yalnızca `src/phy/cuda/` altındadır; çekirdek gövdeleri GPU'suz makinede de sınanır ([orin-nx.md](orin-nx.md) 4.12, 7.3).
- Orin NX'te önce 20 MHz hedeflenir. 40 MHz'in sığdığı kanıtlı değildir; aygıtta ölçülür ([orin-nx.md](orin-nx.md) 6.2).
- Birinci hedef x86'dır; Orin NX işi koşut yürür ([work-packages.md](../plan/work-packages.md), J paketleri).

---

## 6. Doğrulama

Aynı yığın üç ortamda koşar; değişen yalnızca radyo sürücüsüdür: adımlı yazılım kanalı, gerçek zamanlı yazılım kanalı, SDR ([platform.md](platform.md) 3). Kabul, bizim yazmadığımız karşı uçlarladır ([phy.md](phy.md) 8, [ran-protocols.md](ran-protocols.md) 13, [core-network.md](core-network.md) 9, [ims.md](ims.md) 10). Sıra ve bitiş ölçütleri: [roadmap.md](../plan/roadmap.md).
