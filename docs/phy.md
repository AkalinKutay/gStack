# gStack gNB Fiziksel Katman (L1) Tasarımı

Kapsam: 5G NR SA gNB L1. Referans yapılandırma: n78, 30 kHz SCS, TDD, 1 TX + 1 RX (USRP B206mini-i). Boyutlandırma 40 MHz, ilk doğrulama 20 MHz.

Süre hesapları ve CPU numaraları birinci hedef olan i7-1355U içindir. İkinci hedefin (Jetson Orin NX 16 GB) çekirdek yerleşimi, GPU'daki L1'i ve süreleri `orin-nx.md`'dedir. İki hedefin ortak sözleşmesi Bölüm 6'dır.

Gösterim:
- `[211] 7.3.1` = kaynak kısaltması + madde. Kaynak listesi Bölüm 0'dadır.
- **hesap** = verilen formülle bulunan değer. **hedef** = ölçülmemiş tasarım hedefi. **ön ölçüm** = bu makinede ölçülmüş değer (komut ve koşul Bölüm 5.3).
- μ = 1 (30 kHz). κ = 64. Tc = 1/(480·10³·4096) s ([211] 4.1).
- `c(n)`: [211] 5.2.1 Gold dizisi (uzunluk 31, Nc = 1600).

---

## 0. Kaynaklar

| Kısaltma | Belge | URL |
|---|---|---|
| [211] | TS 38.211 V17.11.0 | https://www.etsi.org/deliver/etsi_ts/138200_138299/138211/17.11.00_60/ts_138211v171100p.pdf |
| [211-15] | TS 38.211 V15.8.0. Yalnızca V17.11.0'ın PDF'inde görünmeyen üç yer için: 7.3.2.3'teki c_init formülü; 7.3.1.6'da `dedicated` eşlemenin demet boyları ve son demet kuralı; 7.4.1.5.3'teki CSI-RS eşleme formülü | https://www.etsi.org/deliver/etsi_ts/138200_138299/138211/15.08.00_60/ts_138211v150800p.pdf |
| [212] | TS 38.212 V17.13.0 | https://www.etsi.org/deliver/etsi_ts/138200_138299/138212/17.13.00_60/ts_138212v171300p.pdf |
| [213] | TS 38.213 V17.14.0 | https://www.etsi.org/deliver/etsi_ts/138200_138299/138213/17.14.00_60/ts_138213v171400p.pdf |
| [214] | TS 38.214 V17.16.0 | https://www.etsi.org/deliver/etsi_ts/138200_138299/138214/17.16.00_60/ts_138214v171600p.pdf |
| [104] | TS 38.104 V17.23.0 | https://www.etsi.org/deliver/etsi_ts/138100_138199/138104/17.23.00_60/ts_138104v172300p.pdf |
| [141] | TS 38.141-1 V17.20.0 | https://www.etsi.org/deliver/etsi_ts/138100_138199/13814101/17.20.00_60/ts_13814101v172000p.pdf |
| [101] | TS 38.101-1 V17.23.0 | https://www.etsi.org/deliver/etsi_ts/138100_138199/13810101/17.23.00_60/ts_13810101v172300p.pdf |
| [331] | TS 38.331 V17.18.0 | https://www.etsi.org/deliver/etsi_ts/138300_138399/138331/17.18.00_60/ts_138331v171800p.pdf |
| [133] | TS 38.133 V17.23.0 | https://www.etsi.org/deliver/etsi_ts/138100_138199/138133/17.23.00_60/ts_138133v172300p.pdf |
| [300] | TS 38.300 V17.17.0 | https://www.etsi.org/deliver/etsi_ts/138300_138399/138300/17.17.00_60/ts_138300v171700p.pdf |
| [501] | TS 33.501 V17.16.0 | https://www.etsi.org/deliver/etsi_ts/133500_133599/133501/17.16.00_60/ts_133501v171600p.pdf |
| [B206] | USRP B206mini-i Specifications, 379222A-01 | https://www.ettus.com/wp-content/uploads/2025/09/usrp_b206mini-i_specifications.pdf |
| [UHD] | UHD Manual, B200 serisi | https://uhd.readthedocs.io/en/latest/page_usrp_b200.html |
| [FAPI-M] | NVIDIA Aerial, SCF FAPI message details | https://docs.nvidia.com/aerial/cuda-accelerated-ran/latest/cubb/cubb_integration_guide/scf_fapi/message_details.html |
| [FAPI-S] | NVIDIA Aerial, SCF FAPI standard support | https://docs.nvidia.com/aerial/cuda-accelerated-ran/latest/cubb/cubb_integration_guide/scf_fapi/standard_support.html |
| [OAI-F] | OAI FEATURE_SET | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/doc/FEATURE_SET.md |
| [OAI-U] | OAI nrUE çalıştırma | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/doc/runmodem-nrue.md |
| [OAI-Z] | OAI ZMQ radyo aygıtı | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/radio/zmq/README.md |
| [OAI-P] | OAI physical simulators | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/doc/physical-simulators.md |
| [SIO] | Sionna deposu (`test/unit/`) | https://github.com/NVlabs/sionna |
| [MLB] | MathWorks 5G Toolbox, NR-TM ve FRC üretimi | https://www.mathworks.com/help/5g/ug/5g-nr-tm-waveform-generation.html |
| [CRC] | Gopal ve ark., Intel 323102, Aralık 2009 (ayna) | https://kib.kiev.ua/x86docs/Intel/WhitePapers/323102-XXX.pdf |
| [SCL] | Balatsoukas-Stimming ve ark., LLR tabanlı SCL | https://arxiv.org/abs/1401.3753 |
| [GAMS] | Generalized Adjusted Min-Sum, 5G LDPC | https://arxiv.org/abs/2310.15801 |

---

## 1. Hücre parametreleri

### 1.1 Numeroloji

| Parametre | Değer | Kaynak |
|---|---|---|
| Alt taşıyıcı aralığı | 30 kHz, normal CP | [211] Tablo 4.2-1 |
| Sembol/slot, slot/çerçeve, slot/alt çerçeve | 14, 20, 2 | [211] Tablo 4.3.2-1 |
| Slot süresi | 0,5 ms | hesap: 10 ms / 20 |
| Faydalı sembol süresi | 33,33 µs | hesap: 2048κ·2⁻¹·Tc |
| CP (l ≠ 0) | 2,34 µs | hesap: 144κ·2⁻¹·Tc, [211] 5.3.1 |
| CP (l = 0, her slotun ilk sembolü) | 2,86 µs | hesap: (144κ·2⁻¹+16κ)·Tc, [211] 5.3.1 |

[211] 5.3.1'e göre uzun CP, alt çerçeve içinde l = 0 ve l = 7·2^μ = 14 sembollerindedir. μ = 1'de bu, her slotun ilk sembolüdür.

### 1.2 Bant genişliği ve örnekleme

| Parametre | 20 MHz | 40 MHz | Kaynak |
|---|---|---|---|
| N_RB | 51 | 106 | [104] Tablo 5.3.2-1 |
| Alt taşıyıcı sayısı | 612 | 1272 | hesap: 12·N_RB |
| İşgal edilen bant | 18,36 MHz | 38,16 MHz | hesap: 12·N_RB·30 kHz |
| Asgari koruma bandı (tek yan) | 805 kHz | 905 kHz | [104] Tablo 5.3.3-1 |
| **Örnekleme hızı** | **23,04 MS/s** | **46,08 MS/s** | karar |
| **FFT boyu** | **768** | **1536** | hesap: fs / 30 kHz |
| CP / uzun CP (örnek) | 54 / 66 | 108 / 132 | hesap: süre · fs |
| Örnek/slot | 11520 | 23040 | hesap: fs · 0,5 ms |
| Ana saat (MCR) | 46,08 MHz | 46,08 MHz | karar |

Donanıma uygunluk:

| Sınır | Değer | Tasarımdaki değer |
|---|---|---|
| Azami I/Q hızı | 61,44 MS/s [B206] | 46,08 MS/s |
| Azami bant genişliği | 56 MHz [B206] | 38,16 MHz |
| MCR aralığı | 5–61,44 MHz; 56 MHz üstü önerilmez [UHD] | 46,08 MHz |
| Örnekleme hızı kuralı | MCR, hızın tam katı olmalı [UHD] | 46,08/46,08 = 1; 46,08/23,04 = 2 |

2048/1024 noktalı FFT (61,44 / 30,72 MS/s) seçilmedi: 40 MHz için gereken 61,44 MHz MCR, [UHD]'nin önermediği bölgededir; ayrıca örnek ve FFT yükü 4/3 kat artar. Kod, FFT boyunu {768, 1024, 1536, 2048} kümesinden çalışma anında alır.

### 1.3 Frekans yerleşimi

| Kural | Değer | Kaynak |
|---|---|---|
| n78 | 3300–3800 MHz, TDD | [101] Tablo 5.2-1 |
| NR-ARFCN → frekans (3–24,25 GHz) | F = 3000 MHz + 15 kHz·(N_REF − 600000) | [104] Tablo 5.4.2.1-1 |
| n78, 30 kHz raster | 620000–<2>–653332 | [104] 5.4.2.3 |
| Raster kaynak elemanı | n_PRB = ⌊N_RB/2⌋; k = 0 (N_RB çift), k = 6 (N_RB tek) | [104] Tablo 5.4.2.2-1 |
| SSB deseni ve GSCN | Case C, 7711–<1>–8051 | [104] 5.4.3.3 |
| GSCN → frekans | SS_REF = 3000 MHz + N·1,44 MHz; GSCN = 7499 + N; SSB'nin 120. alt taşıyıcısı | [104] 5.4.3.1, 5.4.3.2 |

Üç frekans ayrı alanlarla verilir; hepsi NR-ARFCN'dir. μ = 1 tek SCS olduğundan k0 = 0 ([211] 5.3.1).

| `ConfigRequest` alanı | Anlam | Kullanan |
|---|---|---|
| `dl_carrier_center_arfcn`, `ul_carrier_center_arfcn` | Taşıyıcı merkezi f0: ızgaranın 6·N_RB numaralı alt taşıyıcısı (hesap: Tablo 5.4.2.2-1'deki RE, N_RB = 51'de 306, 106'da 636). TDD'de eşit | SDR ayarı, faz telafisi (1.4) |
| `dl_point_a_arfcn`, `ul_point_a_arfcn` | Point A: CRB0'ın 0. alt taşıyıcısı ([211] 4.4.4.2); RRC `absoluteFrequencyPointA` ([331] 6.3.2) | CRB0'a göre diziler, SSB konumu |
| `ssb_arfcn` | SSB'nin mutlak frekansı: SSB'nin 120. alt taşıyıcısı (SS_REF); RRC `absoluteFrequencySSB` ([331] 6.3.2) | SSB konumu; L3'te K_NG-RAN* türetmesinin ARFCN-DL girdisi ([501] A.11, [300] 13.3) |

Bağıntılar (hesap; 1 ARFCN adımı = 15 kHz; N_grid,start = `offsetToCarrier`, 30 kHz'lik RB, [211] 4.4.2):

- N_PointA = N_merkez − 2·(12·N_grid,start + 6·N_RB)
- N_SSB = 600000 + 96·(GSCN − 7499)
- Δ = N_SSB − 240 − N_PointA: SSB'nin 0. alt taşıyıcısının Point A'ya uzaklığı
- c = ⌊Δ/24⌋: SSB'nin başladığı 30 kHz'lik ortak RB (CRB)
- `offsetToPointA` = 2c, k_SSB = Δ − 24c (0…23)

`offsetToPointA` 15 kHz'lik RB sayar, ama gösterdiği RB'nin aralığı `subCarrierSpacingCommon`'dur ve 0. alt taşıyıcısı 30 kHz'lik ortak ızgaradaki bir RB'nin 0. alt taşıyıcısıyla çakışır ([211] 4.4.4.2, 7.4.3.1). Bu yüzden 30 kHz ortak SCS'de her zaman **çifttir**; kalan 0–23 alt taşıyıcı k_SSB'dedir.

**GSCN seçim ve denetim kuralı** (karar). Yapılandırma yüklenirken üç koşul birlikte denetlenir; o = CORESET0 ofseti ([213] Tablo 13-4: indeks 10, 11, 12 → 12, 14, 16 RB; 48 RB, 1 sembol):

| # | Koşul | Formül |
|---|---|---|
| 1 | SSB taşıyıcının içinde | 24·N_grid,start ≤ Δ ve Δ + 480 ≤ 24·(N_grid,start + N_RB) |
| 2 | Ortak SCS ızgarası | `offsetToPointA` = 2c (çift), k_SSB = Δ − 24c, k_SSB çift |
| 3 | CORESET0 taşıyıcının içinde | 0 ≤ c − N_grid,start − o ve c − N_grid,start − o + 48 ≤ N_RB |

- CORESET0'ın ilk PRB'si c − N_grid,start − o'dur: ofset, CORESET0'ın en küçük RB'sinden SSB'nin ilk RB'siyle örtüşen ortak RB'ye kadardır ([213] 13).
- Biri tutmazsa sonuç `InvalidConfig`'tir ve hücre başlatılmaz; değer sessizce düzeltilmez.
- CORESET0 indeksi GSCN'ye bağlıdır. N_grid,start = 0'da koşul 3'ün izin verdiği c aralığı (hesap):

| | İndeks 10 | İndeks 11 | İndeks 12 |
|---|---|---|---|
| 20 MHz (51 RB) | 12–15 | 14–17 | 16–19 |
| 40 MHz (106 RB) | 12–70 | 14–72 | 16–74 |

- **Seçim:** GSCN verilmezse 7711–8051 taranır, üç koşulu en az bir indeksle sağlayanlardan N_SSB'si N_merkez'e en yakın olan alınır (eşitlikte küçük GSCN). İndeks verilmezse geçerli en büyük indeks alınır; CORESET0 taşıyıcının alt kenarına en yakın yere düşer ve üstte kalan PRB'ler bitişik olur.
- Kapsam (hesap; n78'in tüm çift ARFCN merkezleri, N_grid,start = 0): koşul 1'i sağlayan (merkez, GSCN) çiftlerinin koşul 3'ü de sağlayan payı 20 MHz'te %26, 40 MHz'te %73'tür. Her merkezde 20 MHz'te en az 2, 40 MHz'te en az 15 geçerli GSCN ve her indeks için en az bir GSCN vardır.

Örnekler (hesap; N_grid,start = 0; ilk satırlar `ran-protocols.md` 6.1'deki örnek hücredir):

| N_merkez | Bant | N_PointA | GSCN | N_SSB | Δ | c | `offsetToPointA` | k_SSB | Geçerli indeks |
|---|---|---|---|---|---|---|---|---|---|
| 632628 | 20 MHz | 632016 | 7839 | 632640 | 384 | 16 | 32 | 0 | 11, 12 |
| 632628 | 40 MHz | 631356 | 7839 | 632640 | 1044 | 43 | 86 | 12 | 10, 11, 12 |
| 640000 | 20 MHz | 639388 | 7915 | 639936 | 308 | 12 | 24 | 20 | 10 |
| 640000 | 20 MHz | 639388 | 7916 | 640032 | 404 | 16 | 32 | 20 | 11, 12 |
| 640000 | 40 MHz | 638728 | 7908 | 639264 | 296 | 12 | 24 | 8 | 10 |
| 640000 | 40 MHz | 638728 | 7923 | 640704 | 1736 | 72 | 144 | 8 | 11, 12 |

640000 merkezinde 20 MHz için yalnızca 7915 ve 7916, 40 MHz için 7908–7923 geçerlidir (hesap).

- **İş bölümü:** L2 tüm değerleri tek kaynaktan (merkez, GSCN, CORESET0 indeksi) türetir. L1, `Config`'te aynı üç koşulu ve yukarıdaki bağıntıları bağımsız olarak yeniden hesaplar. CORESET0 indeksini `ssb.mib` içindeki `controlResourceSetZero`'dan okur (a₁₃…a₁₆; [331] 6.2.1, 6.2.2 alan sırası, hesap) ve iletideki `ssb-SubcarrierOffset` = k_SSB mod 16 ile `dmrs-TypeA-Position` alanlarını da karşılaştırır.
- Çalışırken gelen `SsbPdu.mib` aynı denetimden geçer; tutmazsa `InvalidPdu` üretilir ve son geçerli MIB yayınlanmayı sürdürür.
- CRB0'a göre tanımlı diziler (PDSCH, PUSCH, PUCCH F2 DMRS; CSI-RS) ızgaraya 12·(N_grid,start + PRB) ofsetiyle yazılır.
- Merkez ARFCN çift olmalıdır (raster adımı <2>); SS_REF 30 kHz'in katı olduğundan (hesap: 1,44 MHz / 30 kHz = 48) Δ ve k_SSB çift çıkar, SSB aynı IFFT ızgarasına oturur. Aksi `InvalidConfig`.

### 1.4 Faz telafisi

[211] 5.4, taşıyıcı fazını her OFDM sembolünün başında (CP sonrası) sıfırlar. SDR ise sürekli fazlı karıştırır. Bu yüzden:

- TX: sembol l, `exp(−j2π·f0·(t_start,l + N_CP,l·Tc))` ile çarpılır.
- RX: eşlenik katsayı uygulanır.
- f0 = `dl_carrier_center_arfcn` frekansı. Bir alt çerçevedeki 28 katsayı yapılandırma anında hesaplanır. Merkez ARFCN çift olduğundan ikinci 14 katsayı ilkinin aynısıdır; tablo yine 28'dir.
- Telafi frekans alanında, IFFT öncesi ızgara ölçeklemesiyle birleştirilir.
- PRACH'e uygulanmaz: [211] 5.4 PRACH için sembol başına faz sıfırlaması tanımlamaz.

### 1.5 TDD deseni

`TDD-UL-DL-Pattern` alanları [331] 6.3.2: `dl-UL-TransmissionPeriodicity`, `nrofDownlinkSlots`, `nrofDownlinkSymbols`, `nrofUplinkSlots`, `nrofUplinkSymbols`. DL ve UL arasında kalan semboller esnektir ([213] 11.1).

| Aday | Periyot | S slotu (DL:boş:UL) | Dayanak | Durum |
|---|---|---|---|---|
| **7D1S2U** | 5 ms | 6:4:4 | [104] Tablo 8.2.1.1-1 ve [141] 4.9.2.2 test deseni | Varsayılan |
| DDDSU | 2,5 ms | 10:2:2 | 2,5 ms periyot μ = 1'de geçerli ([213] 11.1) | Desteklenir |

- L1 deseni sabit varsaymaz; her sembol için D/U/F türünü yapılandırmadan üretir.
- 7D1S2U seçimi: başarım gereksinimleri ve FR1 test modelleri bu desenle tanımlıdır.
- RX→TX ve TX→RX UE geçişi FR1'de 25600·Tc = 13,02 µs ([211] Tablo 4.3.2-3); 4 boş sembol bunu karşılar (hesap: 4·35,68 µs = 142,7 µs).

Üst sınır hızları (hesap: TBS [214] 5.1.3.2 / periyot; SSB, CORESET0, TRS, SRS, PRACH kaybı düşülmemiştir; DL S=1, L=13, UL L=14, 2 DMRS sembolü, R = 948/1024):

| | 20 MHz 64QAM | 20 MHz 256QAM | 40 MHz 64QAM | 40 MHz 256QAM |
|---|---|---|---|---|
| DL TBS/slot (bit) | 36896 | 50184 | 77896 | 104496 |
| UL TBS/slot (bit) | 40976 | 54296 | 83976 | 112648 |
| 7D1S2U DL (7 tam slot) | 51,7 Mb/s | 70,3 Mb/s | 109,1 Mb/s | 146,3 Mb/s |
| 7D1S2U UL (2 slot) | 16,4 Mb/s | 21,7 Mb/s | 33,6 Mb/s | 45,1 Mb/s |
| DDDSU DL (3 tam slot) | 44,3 Mb/s | 60,2 Mb/s | 93,5 Mb/s | 125,4 Mb/s |
| DDDSU UL (1 slot) | 16,4 Mb/s | 21,7 Mb/s | 33,6 Mb/s | 45,1 Mb/s |

### 1.6 UL zamanlaması

- N_TA,offset = 25600·Tc (FR1, E-UTRA veya NB-IoT ile bir arada çalışma yok) [133] Tablo 7.1.2-2 → 300 örnek (23,04 MS/s), 600 örnek (46,08 MS/s) (hesap).
- UL çerçevesi gNB alıcısına DL çerçeve sınırından bu kadar erken gelir. RX penceresi bu değerle kaydırılır.
- TA adımı (μ = 1): 16·64·Tc/2 = 512·Tc = 260,4 ns ([213] 4.2). RAR'da T_A = 0…3846; MAC CE'de N_TA,yeni = N_TA,eski + (T_A − 31)·512, T_A = 0…63.

---

## 2. DL zinciri

Ortak kurallar:
- Izgara: `cf32`, slot başına [14][12·N_RB], sembol öncelikli bitişik bellek.
- Kanallar ızgaraya doğrudan yazar; ara sembol tamponu tutulmaz.
- Güç: her PDU, SSS EPRE'ye göre EPRE ofsetini dB olarak taşır; L1 bunu doğrusal katsayıya önceden çevirir.
- PDSCH DMRS genliği = PDSCH genliği · β_DMRS, β_DMRS = 10^(−β/20) ([214] 4.1, Tablo 4.1-1; tip 1): 1 CDM grubu verisiz → 0 dB, β_DMRS = 1; 2 CDM grubu verisiz → −3 dB, β_DMRS = 10^(3/20) ≈ √2. DCI 1_0 ve bu belgedeki tüm varsayılan PDSCH'ler ikinci durumdadır. L1 oranı `n_cdm_groups_no_data` alanından üretir.

### 2.1 SSB

| # | İşlem | Kaynak |
|---|---|---|
| 1 | N_ID = 3·N_ID1 + N_ID2 | [211] 7.4.2.1 |
| 2 | PSS: d(n) = 1 − 2x(m), m = (n + 43·N_ID2) mod 127; x(i+7) = x(i+4) + x(i) mod 2; [x(6)…x(0)] = 1110110 | [211] 7.4.2.2 |
| 3 | SSS: d(n) = [1 − 2x0((n + m0) mod 127)]·[1 − 2x1((n + m1) mod 127)]; m0 = 15⌊N_ID1/112⌋ + 5·N_ID2, m1 = N_ID1 mod 112; x0(i+7) = x0(i+4) + x0(i), x1(i+7) = x1(i+1) + x1(i); ikisinde [x(6)…x(0)] = 0000001 | [211] 7.4.2.3 |
| 4 | PBCH yükü, A = 32: MIB iletisi (24 bit), SFN'nin 4., 3., 2., 1. LSB'si, yarım çerçeve biti, k_SSB MSB, 2 ayrılmış (Lmax = 8) | [212] 7.1.1 |
| 5 | Yük serpiştirme G(j) | [212] Tablo 7.1.1-1 |
| 6 | 1. karıştırma: s_i = c(j + v·M), M = A − 3 = 29 (Lmax = 8), v = (SFN 3. LSB, 2. LSB). Yarım çerçeve biti ile SFN'nin 2. ve 3. LSB'si karıştırılmaz (s_i = 0) ve bu bitlerde j ilerlemez. c_init = N_ID, SFN mod 8 = 0'da başlatılır | [212] 7.1.2 |
| 7 | CRC24C, Polar (n_max = 9, I_IL = 1), rate matching E = 864 | [212] 7.1.3–7.1.5 |
| 8 | 2. karıştırma, c_init = N_ID, kaydırma v·M_bit, v = SSB indeksinin 3 LSB'si; QPSK | [211] 7.3.3.1, 7.3.3.2 |
| 9 | PBCH DMRS: c_init = 2¹¹(i+1)(⌊N_ID/4⌋+1) + 2⁶(i+1) + (N_ID mod 4) | [211] 7.4.1.4.1 |
| 10 | Eşleme: 4 sembol × 240 alt taşıyıcı; PSS sembol 0, SSS sembol 2 (k = 56…182); PBCH sembol 1–3; DMRS k = v + 4m, v = N_ID mod 4 | [211] 7.4.3.1 |

- Aday başlangıç sembolleri: {2, 8} + 14n, n = 0…3 → Lmax = 8 ([213] 4.1, Case C).
- Tek anten ve tek hüzme olduğundan yalnızca SSB indeksi 0 yayınlanır (karar). Periyot 20 ms: UE ilk erişimde bunu varsayar ([213] 4.1).
- PSS/SSS ve DMRS yapılandırma anında üretilir. PBCH, SFN değiştikçe kodlanır.
- **MIB iş bölümü:** L2, 24 bitlik BCCH-BCH iletisini bir kez kodlar ve `systemFrameNumber` alanını 0 bırakır. SFN'nin tüm 10 bitini L1 yazar: 6 MSB'yi iletideki a₁…a₆'ya (a₀ CHOICE bitidir, [331] 6.2.1, 6.2.2), 4 LSB'yi PBCH yüküne ([212] 7.1.1). Yarım çerçeve biti ve k_SSB MSB'si de L1'dedir. L2 64 ayrı MIB üretmez.
- L1 son geçerli MIB'i saklar; ilk değer `ConfigRequest.ssb.mib`'dir. MIB içeriği değişince L2 yeni iletiyi `SsbPdu.mib` ile verir. L2 mesajı gelmese de SSB doğru SFN ile çıkar.

### 2.2 PDCCH

| # | İşlem | Kaynak |
|---|---|---|
| 1 | DCI yükü L2'den hazır bit dizisi olarak gelir | [212] 7.3.1 |
| 2 | CRC24C; başa 24 adet 1 eklenerek hesaplanır, son 16 CRC biti RNTI ile XOR | [212] 7.3.2 |
| 3 | Polar kodlama: n_max = 9, I_IL = 1, n_PC = 0 | [212] 7.3.3 |
| 4 | Rate matching: E = AL·6·9·2, I_BIL = 0 | [212] 7.3.4; E hesap: CCE = 6 REG, REG başına 9 veri RE |
| 5 | Karıştırma: c_init = (n_RNTI·2¹⁶ + n_ID) mod 2³¹ | [211] 7.3.2.3; formül [211-15] 7.3.2.3'ten okundu |
| 6 | QPSK, CCE→REG eşlemesi | [211] 7.3.2.4, 7.3.2.2 |
| 7 | DMRS: c_init = (2¹⁷(14·n_sf + l + 1)(2N_ID + 1) + 2N_ID) mod 2³¹; REG içinde k = 1, 5, 9 | [211] 7.4.1.3 |

- n_RNTI, yalnızca USS'de `pdcch-DMRS-ScramblingID` yapılandırılmışsa C-RNTI'dır; aksi halde 0.
- CORESET0: serpiştirmeli, L = 6, R = 2, n_shift = N_ID ([211] 7.3.2.2). n78'de asgari kanal genişliği 10 MHz olduğundan [213] Tablo 13-4 geçerlidir.
- CORESET0 varsayılanı 48 RB, 1 sembol (8 CCE): 20 ve 40 MHz hücrede aynı değer kullanılabilir (karar; indeks 10–12, GSCN ile birlikte 1.3'teki kurala göre).
- Type0-PDCCH izleme anları L2'nin işidir: n0 = (O·2^μ + ⌊i·M⌋) mod 20 ([213] 13, Tablo 13-11).
- DMRS referans noktası: CORESET0'da CORESET'in ilk RB'si, diğerlerinde CRB0 ([211] 7.4.1.3.2).
- UE'ye özel CORESET: serpiştirmesiz (karar). Serpiştirmeli eşleme de gerçeklenir.
- CCE seçimi (karma işlevi, [213] 10.1) L2'dedir; L1 yalnızca `cce_index` ve `aggregation_level` alır.

### 2.3 PDSCH

| # | İşlem | Kaynak |
|---|---|---|
| 1 | TB CRC: A > 3824 → CRC24A, aksi halde CRC16 | [212] 7.2.1 |
| 2 | BG2: A ≤ 292 veya (A ≤ 3824 ve R ≤ 0,67) veya R ≤ 0,25; aksi halde BG1 | [212] 7.2.2 |
| 3 | Bölütleme: K_cb = 8448 (BG1) / 3840 (BG2); C > 1 ise CB başına CRC24B; dolgu bitleri | [212] 7.2.3, 5.2.2 |
| 4 | LDPC kodlama | [212] 7.2.4, 5.3.2 |
| 5 | Rate matching (I_LBRM = 1), RV, bit serpiştirme | [212] 7.2.5, 5.4.2 |
| 6 | CB birleştirme | [212] 7.2.6 |
| 7 | Karıştırma: c_init = n_RNTI·2¹⁵ + q·2¹⁴ + n_ID | [211] 7.3.1.1 |
| 8 | Modülasyon: QPSK, 16QAM, 64QAM, 256QAM | [211] 7.3.1.2, 5.1 |
| 9 | Tek katman; VRB'ye eşleme | [211] 7.3.1.3–7.3.1.5 |
| 10 | VRB→PRB: serpiştirmesiz veya serpiştirmeli (R = 2); üç durum aşağıda | [211] 7.3.1.6 |
| 11 | DMRS: tip 1, tek sembol, port 1000, c_init = (2¹⁷(14·n_sf + l + 1)(2N_ID + 1) + 2N_ID + n_SCID) mod 2³¹; genlik β_DMRS ile çarpılır | [211] 7.4.1.1; [214] 4.1 |
| 12 | SSB PRB'leri (SIB1 hariç, aşağıda), CSI-RS ve rezerve RE'lerin çıkarılması | [214] 5.1.4, 5.1.4.1, 5.1.4.2 |

VRB→PRB durumları ([211] 7.3.1.6; N_start = PDCCH'in geldiği CORESET'in en düşük PRB'si, N_init = CORESET0 boyu, CORESET0 yoksa ilk DL BWP boyu):

| `vrb_context` | Serpiştirmesiz | Serpiştirmeli |
|---|---|---|
| `type0_css` (CORESET0, SI-RNTI) | PRB = n + N_start | L = 2, N_init RB, ⌈N_init/2⌉ demet |
| `css` (diğer ortak arama uzayı, DCI 1_0) | PRB = n + N_start | L = 2; PRB kümesi N_start…N_start + N_init − 1; demet sayısı ⌈(N_init + (N_BWP,start + N_start) mod L)/L⌉; ilk demet L − ((N_BWP,start + N_start) mod L) RB |
| `dedicated` | PRB = n | L = 2 veya 4; ⌈(N_BWP,size + (N_BWP,start mod L))/L⌉ demet; ilk demet L − (N_BWP,start mod L) RB, son demet (N_BWP,start + N_BWP,size) mod L RB (0 ise L); demet boyları [211-15] 7.3.1.6 |

DMRS konumları, tip A, l0 = 2, slot sonuna kadar uzanan tahsis ([211] Tablo 7.4.1.1.2-3):

| Ek konum | DMRS sembolleri | Kullanım |
|---|---|---|
| pos1 | 2, 11 | DCI 1_1 varsayılanı (karar) |
| pos2 | 2, 7, 11 | DCI 1_0 ve RRC öncesi tüm PDSCH: zorunlu ([214] 5.1.6.2) |

- [214] 5.1.6.2: DCI 1_0 ile gelen PDSCH, süresi 2 sembolden uzunsa DMRS sembollerinde taşınmaz.
- DMRS referans noktası CRB0'dır. Tek istisna: PDCCH'i CORESET0'daki Type0-PDCCH ortak arama uzayında ve SI-RNTI'ye yönelik olan PDSCH'te CORESET0'ın en düşük RB'sidir ([211] 7.4.1.1.2). Başka arama uzayından gelen SI, RAR, çağrı ve Msg4 CRB0 kullanır.
- SSB çıkarma kuralı ([214] 5.1.4):

| PDSCH | SSB ile çakışma | `rate_match_ssb` |
|---|---|---|
| SI-RNTI, sistem bilgisi göstergesi 0 (SIB1) | Yasak: UE, PDSCH RE'lerinde SSB olmadığını varsayar. L2 SIB1'i SSB sembolü ve PRB'siyle çakıştırmaz | `false` |
| SI-RNTI, gösterge 1; RA-, P-, TC-RNTI | SSB'li PRB'ler, SSB sembollerinde PDSCH'e kapalı | `true` |
| C-RNTI | Aynı | `true` |

- `rate_match_ssb = false` iken tahsis SSB ile çakışıyorsa L1 PDSCH'i yayınlamaz ve `InvalidPdu` üretir.
- Hiçbir PDSCH'te DMRS RE'si kapalı RE ile çakışamaz ([214] 5.1.4); aynı denetim uygulanır. `n_cdm_groups_no_data = 2` iken kapalı RE, DMRS sembolünde boş bırakılan CDM grubuna da düşemez: gösterilen CDM grupları CSI-RS ile çakışamaz ([214] 5.1.6.2).
- L1, PDU'nun alanlarını standartla da karşılaştırır; biri tutmazsa `InvalidPdu`:

| Alan | Geçerli değer | Kaynak |
|---|---|---|
| `start_symbol`, `n_symbols` | Yalnız eşleme tipi A: S ≤ l0, L ≥ 3, S + L ≤ 14; l0 = `ConfigRequest.dmrs_type_a_position` | [214] Tablo 5.1.2.1-1 |
| `dmrs_symbol_mask` | Tip A, tek sembol; bu l0 ve l_d = S + L için tablodaki pos0–pos3'ten biri (l0 = 3'te pos0–pos2 ve S + L ≥ 4) | [211] 7.4.1.1.2, Tablo 7.4.1.1.2-3 |
| `css` ve `type0_css`'te (DCI 1_0) | pos2, `n_cdm_groups_no_data = 2`, `n_scid = 0`, serpiştirmede `vrb_bundle_size = 2` | [214] 5.1.6.2; [211] 7.3.1.6, 7.4.1.1.1 |
| `ref_point` | `type0_css`'te `coreset0`, öbürlerinde `crb0`; `type0_css` yalnız SI-RNTI ile; SI- ve P-RNTI `dedicated` olamaz | [211] 7.4.1.1.2; [213] 10.1 |
| `qam_order` | 2, 4, 6 veya 8; SI- ve P-RNTI'de 2 | [211] 7.3.1.2; [214] 5.1.3.1 |
| `power_offset_db` | Sonlu; `CsiRsPdu`'da da | — |
| `tb_scaling` | 0; 1 ve 2 yalnız `css`'te ve SI-RNTI dışında | [214] 5.1.3.2 |
| `data_scrambling_id`, `n_scid` | 0–1023; 0–1 | [211] 7.3.1.1, 7.4.1.1.1 |
| `n_layers`, `dmrs_type`, `dmrs_ports` | 1; 1; yalnız port 1000 | İlk sürüm (tablo, satır 9 ve 11) |
| Tahsis | Boş değil; eşlenmiş her PRB BWP'nin, BWP taşıyıcının içinde | — |

- **SSB slotunda tip A PDSCH, SSB'nin değdiği PRB'leri alamaz.** SSB indeksi 0, sembol 2–5'tedir (2.1); tip A'nın ilk DMRS sembolü l0 = 2 veya 3'tür ([211] 7.4.1.1.2) ve hep bu aralıktadır. SSB'li PRB'de DMRS RE'leri bu yüzden kapalı RE'lere düşer ([214] 5.1.4):

| Konu | Kural |
|---|---|
| Yasak küme | SSB'nin kısmen de olsa değdiği ortak RB'ler: c … c + 19 (k_SSB = 0), c … c + 20 (k_SSB > 0); c: 1.3 |
| Hangi PDSCH | Tip A'nın tümü: SIB1, diğer SI, RAR, çağrı, Msg4, C-RNTI; `rate_match_ssb` değerinden bağımsız |
| Denetlenen | VRB→PRB eşlemesinden **sonraki** PRB'ler; serpiştirmeli eşlemede de |
| Sonuç | Biri bile yasak kümedeyse PDSCH yayınlanmaz, `InvalidPdu`. L2 bu PRB'leri vermez (`ran-protocols.md` 2.4) |

  `rate_match_ssb = true` bu yüzden, SSB indeksi 0'a değen hiçbir tip A tahsisini geçerli kılmaz. SSB'nin sembol 8–11'de olduğu tek indekslerde geçerli birleşimler vardır (örneğin l0 = 2 ve ek DMRS'siz); L1 onları destekler, `/tests/vectors/downlink` sınar.
- CSI-RS RE'leri yalnız C-RNTI ve benzeri RNTI'lerin PDSCH'inde atlanır; SI-, P-, RA- ve TC-RNTI'de UE orada veri bekler ([211] 7.3.1.5). L2, SIB1, SI, çağrı, RAR ve Msg4'ü bu yüzden CSI-RS slotlarına (çift SFN, slot 11 ve 12) koymaz (`ran-protocols.md` 2.4).
- SI-RNTI TBS üst sınırı 2976 bit ([214] 5.1.3.2); aşılırsa `InvalidPdu`.
- `tb_size` ve `ldpc_base_graph` L2'den gelir. TBS kuralı [214] 5.1.3.2, BG kuralı [212] 7.2.2'dir.
  - `new_data = true`: L1 ikisini yeniden hesaplar; uyuşmazlıkta `InvalidPdu`. Bölütlemenin geçerliliği (sonraki madde) burada da denetlenir.
  - `new_data = false`: yeniden hesaplanmaz. Ayrılmış MCS'te (tablo 1: 29–31, tablo 2: 28–31) TBS aynı TB'nin son geçerli DCI'sından ([214] 5.1.3.2), BG ilk iletimin R'sinden ([212] 7.2.2) gelir. L1 yalnızca bölütlemenin geçerliliğini denetler (BG ∈ {1, 2}, bölüt boyu tam sayı, C ≤ `kMaxCb`, N_cb ≥ 24·Z_c (BG1) / 12·Z_c (BG2); PUSCH'ta `out_bits` 8'in katı; aksi `InvalidPdu`).
  - Aynı kural PUSCH için geçerlidir ([214] 6.1.4.2, [212] 6.2.2). TBS hesabı DL ve UL'de ortaktır: `src/phy/common/tb_size.h`.

  L1'in yeniden hesabında iki girdi PDU'nun öbür alanlarından çıkmaz:

| Girdi | L1'in aldığı değer | L2 ve RRC için sonucu |
|---|---|---|
| N_oh (`xOverhead`) | 0 | RRC `xOverhead`'i ne `PDSCH-ServingCellConfig`'te ne `PUSCH-ServingCellConfig`'te yapılandırır (karar). Yapılandırılmamışsa ve SI-, RA-, P-RNTI'da değer zaten 0'dır ([214] 5.1.3.2) |
| S (TB ölçeklemesi) | `PdschPdu.tb_scaling`: 0, 1, 2 → 1; 0,5; 0,25; N_info = S·N_RE·R·Q_m·υ | Alan, DCI 1_0'ın "TB scaling" alanıdır ([214] Tablo 5.1.3.2-2). Yalnız RA-RNTI ve P-RNTI'da 0'dan farklı olabilir; PUSCH'ta ölçekleme yoktur (S = 1) |

### 2.4 CSI-RS ve TRS

| Sinyal | Yapılandırma | Kaynak |
|---|---|---|
| Dizi | c_init = (2¹⁰(14·n_sf + l + 1)(2n_ID + 1) + n_ID) mod 2³¹ | [211] 7.4.1.5.2 |
| Eşleme, 1 port | k = 12·n + k̄, dizi indeksi m′ = ⌊n·ρ⌋ + ⌊k̄·ρ/12⌋; n: CRB numarası, ρ: yoğunluk; satır 1'de k̄ = k0, k0 + 4, k0 + 8, satır 2'de k̄ = k0. k'nin başlangıcı CRB0 | [211-15] 7.4.1.5.3; [211] Tablo 7.4.1.5.3-1 |
| TRS | Satır 1 (1 port, yoğunluk 3); ardışık 2 slotta, slot başına 2 sembol; aralık 4 sembol: {4,8}, {5,9} veya {6,10} | [211] Tablo 7.4.1.5.3-1; [214] 5.1.6.1.1 |
| CQI için NZP CSI-RS | Satır 2 (1 port, yoğunluk 1) | [211] Tablo 7.4.1.5.3-1 |

- TRS periyodu 2^μ·X_p slot, X_p ∈ {10, 20, 40, 80}. TRS bant genişliği 52 RB'den büyükse X_p = 10 kullanılamaz ([214] 5.1.6.1.1).
- Varsayılan: X_p = 20 (40 slot = 20 ms), tam BWP (karar).
- Periyodik CSI-RS (TRS ve CQI kaynağı) `ConfigRequest.periodic_csi_rs` ile bir kez verilir ve L1 tarafından üretilir; `DlTtiRequest`'te tekrarlanmaz. PDSCH'in bu RE'lerden kaçınması `reserved` alanıyla L2'dedir. `CsiRsPdu` yalnızca periyodik olmayan kaynak içindir.
- İlk sürümde zorunlu: TRS ve satır 2 NZP CSI-RS. CSI-IM ve ZP CSI-RS yalnızca rate matching deseni olarak işlenir.
- Periyodik CQI raporu, kanal kaynağının yanında CSI-IM ister ([214] 5.2.1.4.1). `periodic_csi_rs` altı öğedir (karar, periyot 40 slot): slot 11 ve 12'de, sembol 4 ve 8'de dört TRS (satır 1); slot 11, sembol 12'de CQI için NZP (satır 2, alt taşıyıcı 0) ve ZP (satır 4, alt taşıyıcı 4–7). CSI-IM, ZP'nin RE'lerindedir. MAC altısını da `reserved` ile ayırır; L1 ZP'yi (tür 2) kabul eder ve o RE'lere bir şey yazmaz.

### 2.5 OFDM modülasyonu

1. Izgara → IFFT girişine eşleme (DC merkezli, k = 0…12·N_RB−1). Faz telafisi ve güç ölçeği bu adımda çarpılır.
2. N noktalı IFFT (FFTW3f, hizalı bellek). Giriş ve çıkış ayrı dizidir, plan `FFTW_PATIENT | FFTW_NO_BUFFERING`; planlama 1536 için 2–3 s, modülatör + demodülatör için ≈ 8 s'dir, yalnız açılışta. Bir boy ve yönün ölçümü en çok 5 s sürer (`kFftMeasuringLimit`; dolunca o ana kadarki en iyi plan kullanılır), `CpuL1`'in açılışında planlama en çok (4 boy × 2 yön + PRACH'ın 512 noktalı ters FFT'si) × 5 s = 45 s'dir.
3. CP ekleme ([211] 5.3.1).
4. Kırpma sayacı ile `cs16` dönüşümü. RMS seviyesi (`dl_rms_dbfs`) yapılandırılır: bütün alt taşıyıcılarında birim güç (SSS EPRE'si) olan bir sembolün düzeyidir, 0 dBFS = ortalama \|x\|² 32768². Boş RE'li ya da güç ofsetli sembolün düzeyi buna göre değişir. Varsayılan −14 dBFS. −14 dBFS ölçümle doğrulandı: 256QAM EVM sc16 %0,006, sc12 %0,09, kırpma 0; kırpma −11 dBFS'te başlar.
5. DL sembolü olmayan aralıkta sıfır örnek üretilir ve `tx_active` sembol maskesi verilir.

EVM üst sınırları: QPSK %17,5; 16QAM %12,5; 64QAM %8; 256QAM %3,5 ([104] Tablo 6.5.2.2-1).

---

## 3. UL zinciri

### 3.1 OFDM demodülasyonu

`cs16` → `cf32` → CP atma → FFT → faz telafisi → ızgara. FFT penceresi CP'nin içinde, varsayılan CP/2 kadar erken açılır (karar). Erken pencerenin doğrusal fazı, örnekler FFT girişine döngüsel kaydırılarak giderilir; ızgarada ek çarpma yoktur. UL ızgarası tam ölçek birimindedir: |RE|² o elemanın dBFS gücü, sembol toplamı örneklerin ortalama gücüdür (0 dBFS = 32768²). PRACH bu yoldan geçmez (3.2).

### 3.2 PRACH

**Format kararı.** L_RA = 139, Δf_RA = 30 kHz, format A2 ilk sürüm varsayılanıdır; B4 aynı kodla desteklenir. Diğer kısa formatlar tabloyla eklenir. Uzun formatlar (L = 839) ilk sürümde yoktur.

| Parametre | A2 | B4 | Kaynak |
|---|---|---|---|
| Dizi süresi N_u (30 kHz) | 4·1024κ | 12·1024κ | [211] Tablo 6.3.3.1-2 |
| CP (30 kHz), tablo değeri | 288κ | 468κ | [211] Tablo 6.3.3.1-2 |
| CP, uygulanan | 288κ = 9,38 µs | 484κ = 15,76 µs | [211] 5.3.2: N_CP + n·16κ; n = aralığın alt çerçevede 0 veya 0,5 ms anıyla örtüşme sayısı. B4 slot 19'un başında, yani 0,5 ms'de başlar: n = 1. A2 sembol 9'da başlar: n = 0 |
| `prach-ConfigurationIndex` | 100: her çerçeve, alt çerçeve 9, sembol 9, 4 sembol | 159: her çerçeve, alt çerçeve 9, sembol 0, 12 sembol | [211] Tablo 6.3.3.2-3 |
| Slot | 19 | 19 | [211] 5.3.2: alt çerçevede 1 PRACH slotu varsa n_slot = 1 |
| Frekans | 12 RB, k̄ = 2 | 12 RB, k̄ = 2 | [211] Tablo 6.3.3.2-1 |

- Slot 19, 7D1S2U ve DDDSU desenlerinin ikisinde de UL'dir.
- A2 gerekçesi: slotta PUSCH'a yer bırakır ve bağımsız test UE'si OAI nrUE A1–A3, B1–B3'ü destekler, B4'ü desteklemez ([OAI-F]).
- N_CS birimi 1/(139·30 kHz) = 0,240 µs (hesap). `zeroCorrelationZoneConfig` = 14 → N_CS = 46 ([211] Tablo 6.3.3.1-7) → 11,03 µs. A2'de CP (9,38 µs) sınırlayıcıdır: gidiş-dönüş için en çok 1,4 km (hesap: c·9,38 µs/2, gecikme yayılması düşülmeden). Algılayıcının en uzun gecikmesi N_CS = 46'da A2 için 9,38 µs (CP), B4 için 10,42 µs'dir (1,56 km); 0,52 µs erken gelen UE'ye ayrılır (T_e = 0,26 µs, [133] Tablo 7.1.2-1).
- N_CS = 46'da kök başına ⌊139/46⌋ = 3 kaydırma, 64 öndizi için 22 kök gerekir (hesap).

**Algılama adımları:**

1. Fırsatın her sembolünde N örneklik bir pencere alınır (A2: 4, B4: 12). Pencere, PUSCH'un FFT penceresiyle aynıdır (CP/2 erken, 3.1); böylece taşıyıcının öbür alt taşıyıcıları dik kalır. Öndizi, CP'si dahil N örnekte bir yinelendiğinden pencere, uygulanan CP'nin (16κ eki dahil) sonuna göre döngüsel kaydırılır. Tekrarlara hizalı pencerede, iki yanda 30 dB PUSCH varken yanlış alarm ≈ %2, kaçırma ≥ %43 ölçüldü. Bedel: B4'te 0,26 dB; A2'de gecikmeyle artar, hücre kenarında 0,55 dB.
2. Pencereler FFT'den önce evre uyumlu toplanır (FFT doğrusaldır); anten başına tek N noktalı FFT yapılır ve 139 alt taşıyıcı seçilir ([211] 5.3.2, 6.3.3.2).
3. Her kök u için frekans alanındaki referansın eşleniğiyle çarpılır. Referans y_u, [211] 6.3.3.1 DFT'si ile açılışta üretilir.
4. 512 noktalı IDFT ile gecikme profili bulunur (çözünürlük hesap: 1/(512·30 kHz) = 65,1 ns).
5. Profil gücü RX antenleri üzerinde evresiz toplanır.
6. Gürültü tabanı, köklerin profil ortancalarının ortalamasıdır. Eşik n_rx, N_CS ve aranan adım sayısından hesaplanır; 64 öndizi için birlikte hedef %0,05'tir. Aynı kökte zayıf bir tepe, güçlülerin yan loblarının ve en güçlünün genliğinin %10'unun üstünde kalmalıdır. Her öndizi en çok bir kez, en güçlü yolunun gecikmesiyle bildirilir.
7. Çıktı: `preamble_index`, T_A = yuvarla(gecikme / 260,4 ns), SNR, güç.

**Sınırlar:**

- Farklı köklerdeki öndiziler birbirini örter: 1 RX'te 10 dB zayıf olanın ≈ %95'i, 6 dB zayıf olanın %12'si kaçar; 0 dB'de 6 öndizinin %20'si kaçar (2 RX: %0,04).
- Gecikme + kanal yayılması N_CS penceresini aşarsa komşu öndizi de bildirilebilir.
- Slotta ardışık zaman fırsatı desteklenmez: geciken öndizi sonraki fırsatta sahte öndizi üretir. MAC yalnız 100 ve 159'u kullanır.
- Eşik, antenlerde bağımsız gürültü varsayar: n_rx ≥ 2'de bant içi tek kaynaklı girişim (ton, komşu hücre PUSCH'u) yanlış alarm verir; n_rx = 1'de vermez.
- Bildirilen SNR öbür öndizileri ve öndizinin kendi artığını gürültü sayar; A2'de ≈ 13, B4'te ≈ 9 dB'de doyar.

Gereksinim: yanlış alarm ≤ %0,1, algılama ≥ %99 ([104] 8.4.1, 8.4.2). Zaman hatası toleransı 30 kHz'de AWGN 0,26 µs, TDLC300-100 1,77 µs, TDLA30-10 0,41 µs ([104] Tablo 8.4.2.1-1).

### 3.3 PUSCH

CP-OFDM, tek katman. DFT-s-OFDM (transform precoding) ilk sürümde yoktur.

| # | İşlem | Kaynak / yöntem |
|---|---|---|
| 1 | DMRS üretimi: tip 1, c_init biçimi PDSCH ile aynı | [211] 6.4.1.1.1.1 |
| 2 | LS kestirim: ĥ = y·conj(r)/(β_DMRS·\|r\|²); 2 CDM grubu verisizken β_DMRS = 10^(3/20). ĥ böylece veri RE'lerinin kanalıdır | DMRS RE'lerinde (PRB başına 6); [214] 6.2.2, Tablo 6.2.2-1 |
| 3 | Zaman ofseti: komşu DMRS RE'lerinin evre farkı toplamı → τ | düzeltme + TA raporu (3.6) |
| 4 | Frekansta süzme: gecikmelerin ortası giderildikten sonra en çok 4 PRB'lik pencerede doğrusal MMSE süzgeci, kenarlarda ayrı katsayılar. Gecikme modeli (100–2800 ns arası beş yayılma ve bir sağlam model) ile SNR sınıfı (−8…40 dB, 6 dB adım) her iletimde pilotlardan seçilir; en uzun blok 6 PRB'den kısaysa veya SNR düşükse sağlam model kullanılır | hedef yöntem |
| 5 | Zamanda ara değerleme: CFO evresi giderildikten sonra, kestirim hatası ve ölçülen Doppler'le kurulan MMSE ağırlıkları; gürültü ve Doppler küçükken iki sembolde doğrusala yaklaşır | tek DMRS sembolünde sabit |
| 6 | Gürültü varyansı: β_DMRS²·(LS ile süzülmüş kestirim farkının gücü), süzgeç serbestlik derecesiyle düzeltilir | σ² veri RE'leri içindir |
| 7 | Eşitleme: n_rx antenli MRC/MMSE: x̂ = Σh*y / (Σ\|h\|² + σ²), yansız ölçekleme. Eşitleme sonrası σ² = (σ² + σ_h²)/Σ\|h\|²; σ_h²: kanal kestiriminin o semboldeki hata gücü. Böylece σ², `demap`'in istediği E\|hata\|²'dir; Σ\|h\|² = 0 ise x̂ = 0, σ² = ∞ (`demap` 0 verir) | n_rx = 1 çalışma, n_rx = 2 uygunluk testi |
| 8 | Yumuşak demodülasyon: max-log LLR, `int8`, doymalı | [211] 5.1 yıldız kümeleri |
| 9 | Ters karıştırma: c_init = n_RNTI·2¹⁵ + n_ID; LLR işaret çevirme. 1–2 bit HARQ-ACK / CSI taşıyan RE'lerde yer tutucular ayrı işlenir (aşağıda) | [211] 6.3.1.1 |
| 10 | UCI ayrıştırma (PUSCH üzerinde UCI varsa) | [212] 6.2.7, 6.3.2 |
| 11 | Ters serpiştirme, ters rate matching (I_LBRM L2'den) | [212] 6.2.5, 5.4.2 |
| 12 | HARQ birleştirme: dairesel tampona doymalı `int8` toplama; etkin satır kümesinin güncellenmesi (4.1) | [212] 5.4.2.1; k0 ← RV |
| 13 | LDPC çözme, CB CRC24B ile erken durdurma | Bölüm 4.1 |
| 14 | TB CRC, CB birleştirme | [212] 6.2.1 |

**Gecikmelerin ortası** (adım 4). 1–3 pilot aralıklı çarpımların evrelerine uydurulan doğrunun eğimidir; gürültüye göre 0'a çekilir: ağırlık = s²/(s² + v).
- s = 0,7 µs: FFT penceresinin CP'de iki yana bıraktığı pay ±1,17 µs'dir (CP/2; 1.1, 3.1); bu aralıkta düzgün dağılımın standart sapması (hesap: 1,17/√3).
- v, eğimin değişintisidir. Hesabında her pilot çarpımı bağımsız bir ölçüm sayılır: pencere başına 1 / 2 / ≥ 4 PRB'de 6 / 12 / 24. Komşu çarpımların ortak gürültüsü evreyi ters yönlerde çevirir ve toplamda, bloğun uçları dışında, sönümlenir. Tek yollu kanalda pilotların gerçek bilgisi 1 PRB'de (≥ 0 dB) 4–5, 2 PRB'de (≥ −4 dB) en az 16, 4 PRB'de en az 50 bağımsız çarpıma eşittir (hesap: eğimin benzetimdeki değişintisi).
- Zamanlama hatasının bedeli, QPSK, −4 dB, 1 RX, 2 DMRS sembolü (AWGN'de 2 PRB: 3 sembol). Hücre: zamanında kayıp; ±1 µs'nin eklediği, iki yönden büyüğü (dB):

| PRB | AWGN | TDLA30-10 | TDLB100-400 | TDLC300-100 |
|---|---|---|---|---|
| 1 | 1,08; +0,17 | 1,14; +0,14 | 1,29; +0,12 | 1,24; +0,17 |
| 2 | 0,38; +0,09 | 0,69; +0,20 | 0,82; +0,20 | 0,85; +0,19 |
| 4 | 0,30; +0,06 | 0,46; +0,16 | 0,60; +0,15 | 0,68; +0,10 |
| 10 | 0,20; +0,01 | 0,33; +0,08 | 0,52; +0,06 | 0,69; +0,09 |
| 4, ±0,26 µs | +0,02 | +0,02 | +0,00 | +0,01 |
| 4, ±0,52 µs | +0,03 | +0,04 | +0,06 | +0,04 |

  TA adımı 30 kHz'te 0,26 µs'dir; son iki satır işletmede beklenen hatadır. −4 dB ortalama SNR'dir: sönüm çukurundaki slotlarda evre bilinmez, merkez 0'a yakın kalır. 16QAM 10 dB ve 64QAM 18 dB'de ±1 µs en çok 0,01 dB ekler. Ölçüm: `tests/phy/channel_estimator/loss.h`, `measure_loss`; nokta başına 600–6000 slot; kalıcı test `TimingErrorLoss`.

**PUSCH DTX** (hedef yöntem). UE, DCI 0_x'i kaçırırsa PUSCH göndermez. Adım 2–6'dan sonra ölçüt eşiğin altındaysa `CrcEntry.pusch = Dtx`:
- LLR yumuşak tampona **eklenmez**, LDPC çalışmaz, `tb_ok = false`. Gürültünün HARQ tamponunu bozması böyle önlenir.
- PUSCH üzerindeki tüm UCI parçaları `Dtx` olur.
- L2'nin sonraki iletim seçimi 6.3'teki `DetState` tablosundadır.
- Hedef: gürültüde `Present` ≤ %1; en düşük çalışma SNR'sinde yanlış `Dtx` ≤ %0,1. Standart sınır bulunmadı.
- Ölçüt: her atlama ve antende süzülmüş ĥ, DMRS sembolleri üzerinde evre uyumlu toplanır; gücünün ortalaması / kestirim gürültüsü. Eşik, F dağılımının %99 noktasından kapalı biçimde hesaplanır. Gürültüde `Present`, bitişik tahsiste ≤ %1,1; ayrık tek PRB'li bitmap'te ≤ %1,9 (ölçüm). BLER'in %10 olduğu SNR'de yanlış `Dtx`, 2 PRB ve üstünde ≤ %0,3. 1 PRB'de %1 ve %0,1 hedefleri birlikte tutmaz; %1 korunur.

**PUSCH üzerinde 1–2 bit UCI, yer tutucular** ([211] 6.3.1.1; [212] Tablo 5.3.3.1-1, 5.3.3.2-1). Vericide x biti karıştırılmadan 1, y biti ise bir önceki karıştırılmış bitin kopyasıdır:

| Bit | Q_m | Kod sözcüğü | Alıcı |
|---|---|---|---|
| 1 | 2 | c0 y | y'nin LLR'si c(i) ile değil **c(i−1)** ile işaretlenir ve c0'a eklenir |
| 1 | 4, 6, 8 | c0 y x … x | y aynı; x bilinen 1'dir, LLR'si atılır |
| 2 | 2 | c0 c1 c2 c0 c1 c2 | Yer tutucu yok; olağan ters karıştırma |
| 2 | 4, 6, 8 | c0 c1 x…x c2 c0 x…x c1 c2 x…x | x atılır; c2 = c0 + c1 |

UCI RE konumları ters karıştırmadan önce [212] 6.2.7'ye göre belirlenir; bu yüzden adım 9 ve 10 aynı RE haritasını kullanır.

**UCI RE sayısı ve yerleşimi** ([212] 6.2.7, 6.3.2.4):
- **Ayrılan RE'ler:** HARQ-ACK 0, 1 veya 2 bitse 2 bitlik HARQ-ACK'e yetecek RE ayrılır (6.2.7, adım 1); hiç HARQ-ACK yokken de. HARQ-ACK 0 bitken bu yalnız CSI-1'i etkiler: CSI-1 bu RE'lere yazılmaz (adım 3), sayıları CSI-1'in üst sınırından düşülür (6.3.2.4.1.2; V17.13.0 düşülecek terimi HARQ-ACK varken tanımlar, V15.9.0 "2 bitten çok değilse" der ve 0'ı da kapsar). CSI-2 ve UL-SCH bu RE'leri kullanır.
- **β:** Ayrılan RE sayısı β_offset^HARQ-ACK ile hesaplanır (6.3.2.4.2.1). CSI-1 varken `beta_offset_harq`, `harq_bits = 0` olsa da geçerli olmalıdır; değeri, 2 bite kadar kullanılan `betaOffsetACK-Index1`'dir ([213] 9.3). β < 1'in 17–20 indeksleri kullanılmaz: kodlanmış bit sayısı bilgi bitinden azken parça hep `Present` ve yanlış çıkar.
- **K_r:** Q' paydasındaki ΣK_r, dolgu bitlerini içerir: K_r = K = 22·Z_c (BG1) veya 10·Z_c (BG2), K' değil (5.2.2).
- **Frekans atlama:** UL-SCH varken bitler atlamalara yarı yarıya bölünür, atlama başına kapasite sınırı uygulanmaz; bu sınır (M₁, M₃) yalnız UL-SCH'siz PUSCH'tadır. Küçük tahsiste ilk atlamanın payı o atlamaya sığmazsa sonraki sembollere, yani ikinci atlamaya geçer. Atlamalı PUSCH'ta ayrılan ACK RE'leri ilk atlamaya sığmazsa `InvalidPdu`: 6.2.7 adım 1 ikinci atlamada aynı RE'leri iki kez seçer.

DMRS konumları (tip A, l0 = 2): atlamasız, 14 sembol: pos1 = 2, 11; pos2 = 2, 7, 11 ([211] Tablo 6.4.1.1.3-3). Atlamalı, atlama başına 7 sembol, pos1: ilk atlamada 2, 6; ikincisinde kendi başından 0, 4 ([211] Tablo 6.4.1.1.3-6).

**DCI 0_0 / 0_1 kısıtı (L2 ve RRC için bağlayıcı sonuç):**
- DCI 0_0 ve RAR ile (RRC öncesi, Msg3 dahil) çizelgelenen PUSCH'ta DMRS tek sembol, tip 1, port 0'dır; ek konum frekans atlamasızsa pos2, atlamalıysa pos1'dir ([214] 6.2.2).
- Aynı PUSCH'ta süre 2 sembolden uzunsa 2 CDM grubu verisizdir, DMRS sembollerinde veri taşınmaz. Süre ≤ 2 sembolse 1 CDM grubu verisizdir (β_DMRS = 1) ve DMRS sembolünün kalan RE'lerinde veri de taşınır ([214] 6.2.2, Tablo 6.2.2-1).
- `mcs-Table = qam256` yalnızca DCI 0_1/0_2 ve configured grant için geçerlidir ([214] 6.1.4.1). DCI 0_0 ile üst sınır 64QAM'dir.
- `txConfig` yapılandırılmazsa UE DCI 0_1 ile çizelgelenemez; `codebook` seçilirse en az bir SRS kaynağı yapılandırılmalıdır ([214] 6.1.1, 6.1.1.1).
- DCI 0_0 ile UL TBS (R = 948/1024, 11 veri sembolü): 20 MHz 36896, 40 MHz 77896 bit; 7D1S2U'da 14,8 / 31,2 Mb/s (hesap).

**HARQ tamponu:**
- Hücre başına 16 UL HARQ süreci ([214] 6.1). Anahtar: (RNTI, harq_id).
- CB başına en çok N_cb = 66·Z_c = 25344 LLR (BG1, Z_c = 384; [212] 5.3.2). 40 MHz, 256QAM: 14 CB → 354816 bayt/TB; 16 süreç → 5,41 MiB/UE (hesap).
- Bellek `open`'da, `L1Options` üst sınırlarına göre ayrılır (6.5): 16·`max_ue` + 16 yumuşak tampon. Ek 16 tampon, çözülürken bırakılan kayıtlar içindir (6.1; hesap: 2 UL slotu · `kMaxPusch` 8). Çözülen CB'ler işaretlenir ve yeniden iletimde tekrar çözülmez; bitleri 6.1'deki `tb_ul` blokunda bekler.

### 3.4 PUCCH

| Format | Uzunluk | Bit | İlk sürüm | Gerekçe |
|---|---|---|---|---|
| 0 | 1–2 sembol | ≤ 2 | **Zorunlu** | Ortak kaynak kümesi indeks 0–2 ([213] Tablo 9.2.1-1); OAI nrUE destekler ([OAI-F]) |
| 1 | 4–14 sembol | ≤ 2 | **Zorunlu** | Ortak kaynak kümesi indeks 3–15; kapsama |
| 2 | 1–2 sembol | > 2 | **Zorunlu** | CSI raporu ve 2 bitten uzun HARQ-ACK |
| 3 | 4–14 sembol | > 2 | Sonra | F2 aynı yükü taşır; kapsama gerekirse |
| 4 | 4–14 sembol | > 2 | Sonra | Aynı |

Uzunluk ve bit sınırları: [211] Tablo 6.3.2.1-1, [213] 9.2.2. RRC öncesi ortak PUCCH kaynağında frekans atlama her zaman açıktır ([213] 9.2.1).

**Format 0** ([211] 6.3.2.3, 6.3.2.2):
1. Düşük PAPR dizisi (12 RE) ve döngüsel kaydırma α, sembol başına atlama dizisiyle üretilir.
2. Her m_cs hipotezi için korelasyon enerjisi:

| Beklenen UCI | m_cs | Kaynak |
|---|---|---|
| Yalnız SR | 0 | [213] 9.2.4 |
| 1 bit HARQ-ACK | 0→0, 1→6 | [213] Tablo 9.2.3-3 |
| 2 bit HARQ-ACK | 00→0, 01→3, 11→6, 10→9 | [213] Tablo 9.2.3-4 |
| 1 bit HARQ-ACK + pozitif SR | 0→3, 1→9 | [213] 9.2.5.1, Tablo 9.2.5-1 |
| 2 bit HARQ-ACK + pozitif SR | 00→1, 01→4, 11→7, 10→10 | [213] 9.2.5.1, Tablo 9.2.5-2 |

   `sr_bits = 1` ve `harq_bits > 0` ise negatif ve pozitif SR satırları birlikte sınanır (1 bit: 4, 2 bit: 8 hipotez); negatif SR yalnız HARQ satırını kullanır.
3. Semboller ve antenler üzerinde evresiz toplanır.
4. Gürültü, aynı PRB'de dinlenen öteki UE'lerin kullanabileceği kaydırmalar ve kazanan dizinin gecikmeden doğan eğimi (tek boyut) dışlanarak ölçülür. Eşik, F dağılımından PUCCH başına %1 yanlış alarma kurulur (hipotez sayısına bölünür); ACK biti başına yaklaşık %0,5 eder. Altında `Dtx`. Aynı kaynaktaki UE'lere birlikte karar verilir: bulunan UE'lerin gecikme kipleri çıkarılır, kalan sızıntı gürültüye eklenir, en çok üç tur.

**Format 1** ([211] 6.3.2.4, 6.4.1.3.1):
1. DMRS çift, veri tek sembollerdedir. Her atlama parçasında OCC ve dizi giderilir.
2. DMRS'ten parça başına kanal kestirilir; veri sembolleri evre uyumlu birleştirilir.
3. BPSK/QPSK kararı ve enerji tabanlı DTX eşiği.
4. Yalnız SR taşıyan F1, sadece pozitif SR'de gönderilir: tek bit, b(0) = 0, BPSK ([213] 9.2.4; [211] 6.3.2.4.1). Negatif SR'de iletim yoktur.
5. SR ve HARQ-ACK ikisi de F1 ise pozitif SR'de HARQ-ACK, SR kaynağında gelir; SR F0, HARQ-ACK F1 ise yalnız HARQ-ACK gelir ([213] 9.2.5.1). İlk durumda L2 iki kaynağı ayrı `PucchPdu` olarak verir, L1 ikisi için de `UciEntry` üretir; L2 `margin_db` değeri büyük olanı kullanır.
6. Aynı kaynakta birden çok F1 desteklenmez (`InvalidPdu`); hücre düzeni F1 kullanmaz (`ran-protocols.md` 2.13).

**Format 2** ([211] 6.3.2.5, 6.4.1.3.2):
1. DMRS k = 3m + 1 (CRB0'a göre); c_init = (2¹⁷(14·n_sf + l + 1)(2N_ID0 + 1) + 2N_ID0) mod 2³¹.
2. LS + frekans süzme, tek dokunuşlu eşitleme, QPSK LLR.
3. Ters karıştırma: c_init = n_RNTI·2¹⁵ + n_ID.
4. UCI = HARQ-ACK ‖ SR ‖ CSI ([212] 6.3.1.1.3). SR, ⌈log₂(K + 1)⌉ bittir; K = çakışan SR kaynağı sayısı; tümü 0 = negatif SR ([213] 9.2.5.1).
5. 3–11 bit: kısa blok kod (32, K), Hadamard tabanlı azami olabilirlik; 12 bit ve üstü: Polar SCL (Bölüm 4.2).
6. **Gerçek PRB sayısı.** PUCCH HARQ-ACK taşıyorsa UE, yapılandırılan `nrofPRBs` = M'yi değil, kod hızını sağlayan en az PRB'yi kullanır ([213] 9.2.3, 9.2.5.1, 9.2.5.2); ilk PRB değişmez:
   - n_rb = min(M, ⌈O / (N_sc·N_sym·Q_m·r)⌉); O = O_ACK + O_SR + O_CSI + O_CRC, N_sc = 12 − 4 = 8, Q_m = 2, N_sym = `nrofSymbols`, r = `maxCodeRate` ([213] Tablo 9.2.5.2-1).
   - O_CRC: O_ACK + O_SR + O_CSI ≤ 11 ise 0, 12–19 ise 6, ≥ 20 ise 11 ([212] 6.3.1.2).
   - M = 2, N_sym = 2, r = 0,25 (`ran-protocols.md` 2.13): PRB başına 8 bit → O = 3–8 bitte 1 PRB, 9 ve üstünde 2 PRB (hesap).
   - HARQ-ACK yoksa (yalnız CSI, CSI + SR) n_rb = M.
   - Hesabı MAC yapar; `PucchPdu.n_rb` gerçek sayıyı taşır. L1 bu değeri değiştirmez; DMRS, gürültü kestirimi, ters karıştırma ve rate matching (E = 16·N_sym·n_rb, [212] Tablo 6.3.1.4-1) yalnız bu PRB'leri kapsar.
7. DTX, her bit sayısında iki ölçütle sınanır; biri eşiğin altındaysa `detection = Dtx`:
   - DMRS'in evre uyumlu gücü / kestirim gürültüsü.
   - 3–11 bit: ρ = \|C_kazanan\| / √(32·Σy²); y = birleştirilmiş 32 LLR, C = Hadamard çıkışı. PUCCH'te ρ eşikleri %5 içindir: 4 / 8 / 9 / 11 bitte 0,47 / 0,58 / 0,60 / 0,65; DMRS ölçütü %20'dir, birlikte %1.
   - PUSCH üstünde 3–11 bit: eşik z(0,02/2^K)/√32, z: normal dağılımın üst kuyruk noktası; 4 / 9 / 11 bitte 0,53 / 0,70 / 0,76. 32'den az LLR'de en çok 0,9·√(n/32). Veri okunduğunda bit başına yanlış ACK ≤ %0,9. 11 bitte 256QAM MCS 20–23'te gerçek ACK'in %15'e kadarı `Dtx` olur; hücrede slot başına en çok 4 ACK vardır.
   - 1–2 bit (PUSCH üstünde): ρ = \|C\| / √(n·Σy²); y yer tutucu x dışındaki ham LLR'ler, n sayıları. Eşik (karar): ρ ≥ min(2,6/√n; 0,9). 1–2 bit için β = 20,0 (indeks 11, UE'nin varsayılanı) kalır: n ≤ 8'de 0,9 geçerlidir; 256QAM MCS 23–27'de 1 bit ACK n = 6 alır, yanlış ACK ≤ %1,6 (ölçüm). β = 31,0 yanlış ACK'i ≤ %1,1'e indirir, ama ACK veriyi deldiğinden MCS 27'de ilk iletim BLER'ini 51 PRB'de 0,36'dan 0,69'a çıkarır; seçilmedi.
   - 12 bit ve üstü: ρ'nun yerini CRC alır (`crc = Fail`), DMRS ölçütünün yerini tutmaz. SCL sekiz yolu da denediğinden saf gürültü CRC6'yı (A = 12–19) %12, CRC11'i (A ≥ 20) %0,4 olasılıkla geçer (ölçüm: `phy_polar_bench --benchmark_filter=false_alarm`).
   - DMRS ölçütü dört gecikme penceresinde (−750, 0, 750, 1500 ns) hesaplanır, en büyüğü alınır. Yanlış alarm hedefi 3–11 bitte %20, 12 bit ve üstünde %5; pencere başına dörtte biri. ν₁ = 2·d·N_kestirim·n_rx, ν₂ = 2·n_rx·N_DMRS − ν₁. d: 1–2 PRB'de 1, 3–7'de 2, 8–11'de 3, 12–16'da 4. N_kestirim: atlamalı 2 sembolde 2, ötekilerde 1; N_DMRS iki sembolün toplamıdır. 1 RX, 2 PRB, 2 sembol: atlamalı F(4, 28) = 3,88 (%5) / 2,71 (%20), atlamasız F(2, 30) = 5,09 / 3,32.
   - Sonuç, A = 12–19: DTX→ACK ≈ 0,05 · 0,12 · 0,5 = %0,3 (hesap; 0,5: yanlış çözülen bitin ACK olması). Benzetim: A = 14 ve 19'da `Present` %4,5–4,9, DTX→ACK %0,27–0,30.

**DTX, tüm biçimler:** DTX→ACK olasılığı ACK/NACK taşıyan her PUCCH biçiminde ≤ %1 olmalıdır ([104] 8.3.1). Eşikler gürültü girişiyle bu sınıra göre ayarlanır. `Detection.margin_db`, ölçütün eşiğe oranıdır ve L2'ye güven bilgisi olarak gider. Yalnız SR taşıyan F0/F1'de `Dtx` negatif SR demektir.

UCI kodlama kuralları ([212] 6.3.1.2–6.3.1.4): A ≤ 11 kısa blok; 12 ≤ A ≤ 19 CRC6; A ≥ 20 CRC11; (A ≥ 360 ve E ≥ 1088) veya A ≥ 1013 iki bölüt. Polar parametreleri Bölüm 4.2'dedir.

### 3.5 SRS

İlk sürümde SRS alıcısı **gerekmez**: tek RX ve tek katmanda ön kodlama veya hüzme seçimi yoktur; zaman ofseti PUSCH DMRS'ten kestirilir. UL zaman ayarı testinde de SRS iletimi isteğe bağlıdır ([104] 8.2.5).

DCI 0_1 kullanılacaksa RRC bir portlu SRS kaynağı yapılandırmak zorundadır (3.3). L2 bu sembolleri PUSCH'tan boş bırakır, L1 işlemez. `SrsPdu` ve `SRS.indication` kimlikleri ayrılmıştır; frekans seçici UL çizelgeleme istenirse eklenir.

### 3.6 Zaman ilerletme ve CFO

**Zaman:**
- PRACH: ilk T_A, 3.2 adım 7.
- τ = −arg(Σ_k ĥ(k+D)·ĥ*(k)) / (2π·D·30 kHz); belirsizlik sınırı ±1/(2·D·30 kHz) (hesap):

| Kanal | DMRS aralığı D | Sınır | Kaynak |
|---|---|---|---|
| PUSCH, DMRS tip 1 | 2 | ±8,33 µs | [211] 6.4.1.1.3 |
| PUCCH F2 | 3 | ±5,56 µs | [211] 6.4.1.3.2.2 |
| PUCCH F0, F1 | 6 (PRB'nin iki yarısı) | ±2,78 µs | hesap: 1/(2·6·30 kHz) |

- L1 `timing_offset_ns` raporlar; T_A komutuna çevirme ve süzme L2'dedir.
- UE'nin TA ayar doğruluğu 30 kHz'de ±256·Tc ([133] Tablo 7.3.2.2-1).

**CFO:**
- UE taşıyıcı hatası, gNB'den alınan taşıyıcıya göre ±0,1 ppm ([101] 6.4.1) → 3,8 GHz'te ±380 Hz (hesap).
- Kestirim: iki DMRS sembolü arasındaki evre farkı. Semboller 2 ve 11 arası 321,1 µs → belirsizlik sınırı ±1557 Hz (hesap: 1/(2·321,1 µs)); ±380 Hz ve Doppler için yeterli.
- Düzeltme sembol başına evre döndürmeyle yapılır; kestirimin yalnız güvenilen kısmı kullanılır (gürültüye göre 0'a çekilir). Kestirim `cfo_hz` olarak raporlanır.
- gNB frekans doğruluğu: geniş alan ±0,05 ppm; orta menzil ve yerel alan ±0,1 ppm ([104] Tablo 6.5.1.2-1). [B206] saat doğruluğu vermez; 10 MHz referans girişi vardır.

---

## 4. Kanal kodlama

### 4.1 LDPC

Kod yapısı ([212] 5.3.2):

| | BG1 | BG2 |
|---|---|---|
| Boyut (satır × sütun) | 46 × 68 | 42 × 52 |
| Bilgi sütunu | 22 | 10 (K_b = 10, 9, 8, 6) |
| Kodlanmış uzunluk | 66·Z_c | 50·Z_c |
| Delinen bilgi biti | ilk 2·Z_c | ilk 2·Z_c |
| Kenar sayısı | 316 | 197 |

Kenar sayıları [212] Tablo 5.3.2-2 ve 5.3.2-3 ayrıştırılarak sayıldı; satır i ≥ 4'te son sütunun (BG1: 22+i, BG2: 10+i) kaydırması 0 olan birim matris olduğu doğrulandı.

**Kodlayıcı:**
- Veri düzeni: her sütun Z_c bitlik paketli blok (6 × 64 bit). Döngüsel kaydırma 64 bitlik kaydır/birleştir ile.
- Çekirdek parite (satır 0–3, λ_i = satır i'nin bilgi kısmı toplamı): p0 ← λ0+λ1+λ2+λ3.
  - BG1, i_LS ≠ 6: p0 doğrudan. BG1, i_LS = 6: satır 1'deki kaydırma 105 mod Z_c geri alınır.
  - BG2, i_LS ∈ {3, 7}: p0 doğrudan. Diğerleri: satır 2'deki kaydırma 1 geri alınır.
  - p1, p2, p3 ikili köşegen yapıdan sırayla bulunur.
  - Dayanak: [212] Tablo 5.3.2-2/-3, satır 0–3, sütun 22–25 / 10–13.
- Uzantı paritesi yalnızca rate matching'in seçtiği satırlar için hesaplanır.
- Kaydırma tabloları [212] tablolarından betikle `ldpc/tables/` altına üretilir, elle yazılmaz.

**Çözücü kararı:** katmanlı (satır sıralı) ofset min-sum, `int8`.

| Konu | Karar |
|---|---|
| Paralellik | Z_c ekseninde `int8` şeritler: AVX2 32, NEON 16; Z_c = 384 → 12 / 24 vektör. CUDA: `orin-nx.md` |
| Döngüsel kaydırma | Sütun sonunda bir vektör boyu başlangıç kopyası, hizasız okuma. Satır, sütunu bir tampondan okur ve kendi kaydırmasıyla döndürülmüş olarak öbürüne yazar; geri döndürme yoktur |
| Satır sırası | Satırlar doğal sırada işlenmez (`kRowOrder`): önce hiç gönderilmeyen iki sütundan yalnız birini, sonra hiçbirini, en son ikisini de içeren satırlar; sınıf içinde az kenarlı önce. Aynı kenar sayısında küçük numaralı satır önce. Kazanç, 4 satırda ≤ 0,03 dB, daha çok satırda çoğunlukla 0,1–0,35 dB (benzetim) |
| Kontrol düğümü | Ofset β tam sayı. Kontrol mesajı sıkıştırılmaz; kenarın kendisi dışındaki en küçük büyüklük, kenarlar üzerinde bir ileri bir geri geçişle bulunur. Ölçüm (BG1, Z_c = 384, 8 yineleme): min1/min2'ye göre E'de %21–26, P'de %1–8 az çevrim. Q_e = sat(L_e − R_e), L_e = sat(Q_e + R_e), sat: [−128, 127]. İstisna: Q_e = 127 iken negatif sayısı çiftse, Q_e = −128 iken tekse R_e = 0 (`kernels.h`) |
| Nicemleme | LLR `int8`, ölçek sabit 4 (`kLlrScale`). β orana ve modülasyona göre seçilmez (`LdpcJob`'da Q_m yok): satır 0–3'te 2; öbür satırlarda ilk 2 yinelemede 2, sonra 1. Zayıf LLR'si çok olan CB'de (aşağıda) öbür satırlarda ilk 4 yinelemede 1, sonra 0. Kontrol mesajı 31'de (7,75 LLR) sınırlanır. Denenen en iyi β'ya göre kayıp ≤ 0,11 dB (benzetim) |
| Dolgu bitleri | +127 |
| Delinmiş bitler | 0 |
| Etkin satır kümesi | Satır 0–3 ve parite sütunundan en az bir bit alınmış satırlar; iletimlerin birleşimi (aşağıda) |
| Yineleme | En çok `ldpc_max_iterations` = 8, en az 4. Sınırı, bekleyen bütün UL slotları için birlikte kurulan plan verir (5.4) |
| Erken durdurma | Her yinelemede sert karar üzerinde CB CRC (C = 1 ise TB CRC). CRC tutsa da bilgi bitlerinden birinin LLR'si 0 ise CB bitmiş sayılmaz: yalnız parite alınmış CB sıfırlarla CRC'yi geçerdi; küçük TB'de yanlış geçişi de azaltır. Sendrom yalnız etkin satırlarla hesaplanır (aşağıda) |
| İş birimi | Gönderilen iş: bir TB'nin CB grubu; içindeki CB'ler bağımsız ve paralel. İşçiye dağıtım 5.4 |

Min-sum ile BP arasındaki kayıp, 4.4'teki kayan noktalı BP referansına göre ölçülür. Bölüm 8.4 sınırları tutmasaydı kontrol düğümü çekirdeği [GAMS] yöntemine çevrilecekti (yayın, sabit noktalı GA-MS için BP'ye 0,1 dB fark bildirir). Kayıp ölçüldü (8.2), geçiş gerekmedi.

**Zayıf LLR'si çok olan CB.** Ölçüt yalnız LLR'lerden çıkar ve her arka uçta aynıdır: kullanılan her sütunun (bilgi, çekirdek paritesi, etkin genişletme satırlarının paritesi) ilk 64 değerine, Z_c < 64 ise ilk 32'sine bakılır (Z_c < 32'de sütun kendini yineler; dolgu bitleri +127'dir). 0 olmayanların yedide birinden çoğu ±1 ise CB böyledir.
- 0'lar sayılmaz: hiç alınmamış sütun sonucu değiştirmemelidir ("Doğruluk gerekçesi", aşağıda).
- 256QAM'ın ve BG2'de 64QAM'ın yeniden iletimlerinde tutar; QPSK'de ±1 payı ortalama en çok sekizde birdir; K' = 40'ta CB'lerin %1–11'i eşiği aşar, kayıp ≤ 0,01 dB. Bu CB'lerde çoğu denetimin söyleyeceği mesaj 1–2 adımdır, β = 2 onu siler.
- Öbür kurala göre kazanç (BLER = 10⁻², 72 kod/iletim, benzetim): 256QAM yeniden iletiminde BG2'de (R = 0,67) 0,08–0,35 dB, BG1'de 0–0,16 dB; BG2'nin 64QAM yeniden iletiminde 0–0,18 dB. En büyük kayıp 0,11 dB'dir (16QAM, BG2, Z_c = 104, 4. iletim). CB başına +0,3–0,7 bin çevrim; 46 satır, 4 yinelemede ≤ %0,5.

**Etkin satır kümesi** (`active_rows`; bit r = temel çizgenin r. satırı, BG1'de 46, BG2'de 42 bit). Sayı değil kümedir. Türetimi:

1. **Çekirdek:** satır 0–3 her zaman kümededir.
2. **Genişletme satırı r ≥ 4:** parite sütunu s = 22 + r (BG1) veya 10 + r (BG2). Bu sütunun dairesel tampondaki yeri [(s − 2)·Z_c, (s − 1)·Z_c)'dir. Bu aralıktan en az bir bit alındıysa r kümededir. N_cb'nin kestiği sütun, kalan kısmından bit alındıysa sayılır.
3. **Bir iletimde alınan konumlar:** k0'dan başlayıp N_cb'de başa dönerek, dolgu konumları atlanıp E_r bit toplanana kadar taranan aralık. TB'nin en büyük E_r'si kullanılır; küme TB'nin C kod bloğunun hepsi için ortaktır.
4. **Birden çok iletimde birleşim** alınır (OR). `new_data = true` ile sıfırlanır.
5. Ölçüt bitin alınmış olmasıdır, LLR'nin değeri değil.

```cpp
// src/phy/ldpc/row_set.h; CpuL1 ve CudaL1 aynı işlevi kullanır
inline constexpr uint64_t kCoreRows = 0xF;
// [first, first + span): bir iletimin taradığı konumlar, dolgu dahil; n_cb'de başa döner
[[nodiscard]] constexpr uint64_t received_rows(uint8_t base_graph, uint16_t lifting_size, uint32_t n_cb,
                                               uint32_t first, uint32_t span) noexcept;
struct RowCount { uint8_t rows; uint16_t edges; };          // kümedeki satır ve kenar sayısı
[[nodiscard]] constexpr RowCount count_rows(uint8_t base_graph, uint64_t active_rows) noexcept;
```

MCS 27, 256QAM, tüm PRB'ler (hesap; satır / kenar):

| Tampon | 40 MHz: küme | Eski tanım (en yüksek dolu sütuna kadar) | 20 MHz: küme | Eski tanım |
|---|---|---|---|---|
| RV 0 | 0–3: 4 / 76 | 4 / 76 | 4 / 76 | 4 / 76 |
| RV 0 + 2 | 0–3, 13–35: **27 / 202** | 36 / 270 | 26 / 197 | 35 / 265 |
| RV 0 + 2 + 3 | 0–3, 13–45: **37 / 248** | 46 / 316 | 36 / 243 | 46 / 316 |
| RV 0 + 2 + 3 + 1 | 0–45: 46 / 316 | 46 / 316 | 45 / 311 | 46 / 316 |

**Doğruluk gerekçesi.** Genişletme satırı r'nin parite sütunu yalnızca o satırda vardır (birim matris; yukarıda). Sütundan hiç bit alınmadıysa LLR'si 0'dır ve satırın her denetiminde büyüklüğü 0 olan bir terim bulunur. Kontrol düğümünün öbür sütunlara mesajı bu yüzden her yinelemede 0'dır: denetim bilgi taşımaz ve satırı atlamak sonucu değiştirmez. Aynısı BP için de geçerlidir. Kanıt: aynı LLR, kümeyle ve 46 satırla çözüldü (BG1, Z_c = 384; yukarıdaki ilk üç tampon; 0, 1,5, 4, 7, 8 dB; 1, 2, 4, 8 yineleme): 82 329 600 APP değerinde fark 0. `received_rows`, bit bit sayan bağımsız hesapla 2688 durumda (iki BG, 28 MCS, dört RV) aynı kümeyi verdi.

**Durma ve sendrom.** Durma ölçütü CB CRC'sidir; yalnız bilgi bitlerine bakar ve kümeden etkilenmez. Sendromun hesaplandığı her yerde (CRC'den önceki ön eleme, metrik, test) yalnız `active_rows` satırları denetlenir: atlanan satırın parite biti hiç alınmamıştır, sert kararı yoktur ve denetimi "hata" sayılmaz.

**Çözücü arayüzü** (`src/phy/ldpc/decoder.h`). `CpuL1`'in (6.5) iç arayüzüdür; L2 onu görmez. `l1-ul` işi gönderir ve beklemez; tamamlanma, kendi yürütücüsüne iş olarak döner.

```cpp
inline constexpr size_t kMaxCb = 16, kMaxLdpcJobs = 32;      // src/phy/common/limits.h
enum class CbStatus : uint8_t { Ok, CrcFail, NotDecoded };   // NotDecoded: süre sınırı, iptal veya arka uç hatası
enum class CbCrc    : uint8_t { Crc24B, Crc24A, Crc16 };     // src/phy/common/cb_crc.h (cuda da kullanır); C > 1: Crc24B; C = 1: TB CRC'si
struct LdpcCodeBlock {
  const int8_t* llr;                 // HARQ tamponu, n_cb LLR; arka uç değiştirmez
  uint8_t*      bits;                // tb_ul blokunda out_bits/8 baytlık aralık
  CbStatus      status;              // arka uç yazar
  uint8_t       iterations;          // arka uç yazar
};
struct LdpcJob {                     // bir TB'nin çözülecek CB grubu; l1-ul'un kMaxLdpcJobs'luk dizisinden
  uint8_t  base_graph;
  uint16_t lifting_size, n_cb;       // Z_c, N_cb
  uint16_t info_bits, filler_bits;   // K' = K − F (CRC dahil), F
  uint16_t out_bits;                 // bits'e yazılan: C > 1 ise K' − 24, C = 1 ise K'
  uint64_t active_rows;              // etkin satır kümesi: bit r = satır r; TB için tek
  CbCrc    crc;
  uint64_t deadline_ns;              // t_son (5.4), CLOCK_MONOTONIC
  std::atomic<bool>    cancel;           // yalnızca l1-ul yazar
  std::atomic<uint8_t> iteration_limit;  // yalnızca l1-ul yazar (5.4); iş sürerken yalnız yükselir
  std::atomic<uint8_t> cbs_left;         // bitmemiş CB: l1-ul submit'ten önce CB sayısını yazar, işçi complete_one'dan ÖNCE
                                         // eksiltir; l1-ul raise_ul için okur
  StaticVector<LdpcCodeBlock, kMaxCb> cbs;
  Executor* completion; Task on_done;        // l1-ul yürütücüsü ve tamamlanma işi
};
class LdpcDecoder {
 public:
  virtual ~LdpcDecoder() = default;
  [[nodiscard]] virtual bool submit(LdpcJob&) noexcept = 0;
  // Ortak planın ölçütü (aşağıda); atama yapmaz. alone: verilen slot sürüyor ve arka uçtaki tek iştir,
  // TB'lerindeki CB sayıları kalan CB'lerdir ve başlamamış sayılır
  [[nodiscard]] virtual bool fits(std::span<const UlPlanSlot>, bool alone) const noexcept = 0;
};
```

**Ortak yineleme planı** (`src/phy/ldpc/ul_plan.h`). Kural ve kod `CpuL1` ile `CudaL1`'de aynıdır; yalnız süre ölçütü `fits` arka uca aittir (CPU: 5.4, GPU: `orin-nx.md` 4.7).

```cpp
inline constexpr uint8_t kMinLdpcIterations = 4;
inline constexpr size_t  kMaxPlanTb = 8;                 // src/phy/common/limits.h; = kMaxPusch
struct UlPlanTb {
  uint64_t ready_ns;                       // çözmenin en erken başlangıcı
  uint64_t active_rows;
  uint16_t lifting_size;
  uint8_t  base_graph, n_cb;               // n_cb: yalnız çözülecek CB'ler; raise_ul'da kalan CB'ler
};
struct UlPlanSlot {                        // bir UL slotunun çözme işi
  uint64_t deadline_ns;                    // bitişin plan sınırı: CpuL1'de t_son − 75 µs (5.4), CudaL1'de t_son
  StaticVector<UlPlanTb, kMaxPlanTb> tbs;  // L2'nin öncelik sırasıyla
  uint8_t  accepted;                       // çıktı; bit i: tbs[i] çözülür
  uint8_t  limit;                          // çıktı: yineleme sınırı; raise_ul'da girdi de: süren slotun sınırı
};
// fits(slots): her slotun kabul edilmiş TB'leri, slotun limit'iyle, deadline_ns'e yetişir mi
template <class Fits> void plan_ul(std::span<UlPlanSlot> slots, uint8_t max_iterations, const Fits& fits) noexcept;
template <class Fits> void raise_ul(UlPlanSlot& running, uint8_t max_iterations, const Fits& fits) noexcept;
```

| Adım | `plan_ul` |
|---|---|
| Girdi | Gönderilen slot u ve, UL slotuysa ve isteği geldiyse, u + 1. Önceden gönderilmiş işler girdide değildir: sınırları değişmez, süreleri `fits`'in başlangıç durumundadır |
| 1. Ortak sınır | Bütün TB'ler kabul edilir. Sınır iki slotta birlikte 8, 7, … 4 denenir; sığan ilk değer alınır |
| 2. Kabul | 4'te de sığmıyorsa TB'ler slot sırasıyla, slot içinde L2'nin öncelik sırasıyla tek tek eklenir. Planı sığmaz yapan TB kabul edilmez: çözülmez, `deadline_hit` ile bildirilir. Sonra 1. adım kabul edilenlerle yinelenir |
| 3. Artan pay | Slotlar sırayla: plan sığdıkça sınır birer artar |

- **Sonuç** (`fits` tuttuğu sürece): TB'lerin tümü 4 yinelemeyle birlikte sığıyorsa hiçbiri süre sınırına düşmez; en düşük sınır olabilecek en yüksek değerdedir; artan pay öndeki slota gider. Tek TB'ye bakan kural ("bu TB'ye sığan en büyük sınır") öndeki slota fazlasını verip arkadakini düşürür.
- u + 1 için kabul ve sınır geçicidir: yalnız u'nun ne kadar kullanabileceğini belirler. u + 1'in kendi planı, o slot gönderilirken kurulur.
- **Yükseltme:** `raise_ul`, süren slot arka uçta **tek başına kaldığında** çağrılır: öndeki slotun son işi bitince veya u + 1 gönderilemeyince (kayıp örnek). Sınır yalnız yükselir. Sınırında durmuş CB yeniden başlamaz.
- **Denetim sayısı** ≤ 31 (hesap: 5 ortak sınır + 2 slot · 8 TB + 5 + 5 yükseltme); yük sığıyorsa 1. Bunun koşulu, yineleme azalınca işin daha geç bitmemesidir. En erken bitene atama koşulu nadiren bozar; o zaman üst sınır 34'tür (hesap: 5 + 16 + 5 + 2 · 4 yükseltme).
- Kanıt: 5 işçili CPU ölçütüyle, slot başına 1–5 TB'li 20 000 rastgele durumda (4…8)² sınırın tümü tarandı. İki slotun 4 yinelemeyle sığdığı 13 473 durumda düşen TB 0'dır; en düşük sınır bir durum dışında taramanınkine eşittir (o durumda en erken bitene atama, yineleme artınca daha kısa sürer). GPU ölçütüyle: `orin-nx.md` A.8.
- Aynı nedenle iki slot 4 yinelemeyle sığmazken yalnız daha yüksek bir çift sığabilir; plan o durumda da TB düşürür. Kural değişmez (karar): slot başına 112 CB'ye kadar 100 000 rastgele durumda 6 kez görüldü, varsayılan `ul_max_cb_per_slot` = 14 ile 100 000 durumda düşen TB 0'dır (hesap).

| Arka uç | Çekirdek | Yürütme |
|---|---|---|
| `avx2` (i7-1355U) | `ldpc/cpu/ldpc_dec_avx2.cpp` | CB başına bir `PoolTask`, `WorkerPool` + `JoinCounter` (5.4) |
| `neon` (Orin NX yedeği) | `ldpc/cpu/ldpc_dec_neon.cpp` | Aynı; işçi sayısı thread planından (`platform.md` 4.9) |

Seçim `ldpc_backend: avx2 | neon` anahtarıyladır; verilmezse mimariye göre yapılır, mimariye uymayan değer açılış hatasıdır (`platform.md` 4.7). GPU'nun çözücüsü `CudaL1`'in içindedir (`orin-nx.md` 4.8) ve bu arayüzü kullanmaz.

**CB CRC'si ve yazılan bitler.** A: TB boyu (bit). TB CRC'si A > 3824 ise 24A, değilse 16 bittir ([212] 6.2.1).

| | C > 1 | C = 1 |
|---|---|---|
| `crc` | `Crc24B` | `Crc24A` veya `Crc16`: TB CRC'sinin kendisi |
| `info_bits` = K' | (A + 24)/C + 24 | A + 24 veya A + 16 |
| `out_bits` | (A + 24)/C | K' |
| `bits` | TB başı + r·`out_bits`/8 (r: CB numarası) | TB başı |
| `Ok` ne demek | CRC24B tuttu | TB CRC tuttu |
| `l1-ul`'un işi | Tüm CB'ler `Ok` ise blok üzerinde TB CRC24A'yı denetler | TB CRC'yi yeniden hesaplamaz |

- **CRC24B yalnızca denetlenir, bloka yazılmaz.** Arka uç onu kendi çalışma alanında tutar. Yazılsaydı komşu CB'nin ilk 3 baytı ezilir ve iki işçi aynı baytlarda yarışırdı.
- Arka uç [`bits`, `bits` + `out_bits`/8) dışına bayt yazmaz. `out_bits` her zaman 8'in katıdır (6.1). `Ok` olmayan CB'nin aralığındaki içerik tanımsızdır.

**Veri düzeni** hiçbir vektör genişliğine bağlı değildir:
- LLR: `int8`, pozitif = 0 biti. Sıra, [212] 5.4.2.1 dairesel tampon sırasıdır; Z_c'lik sütunlar bitişiktir, dolgu veya sarma kopyası yoktur. Yalnızca CB başlangıcı hizalıdır (64 bayt). Tampon ilk 2·Z_c biti içermez; dolgu biti konumları 0'dır. Bu ikisinin çözücü değerlerini (0, +127) arka uç koyar.
- Çıkış bitleri: paketli, ilk bit baytın en anlamlı biti; dolgu biti yoktur.
- Dönüşümün yeri arka ucun kendi çalışma alanıdır: şerit düzeni, sarma kopyası, kontrol mesajı düzeni ve CB'lerin yan yana dizilmesi orada kalır. CPU'da bu, işçinin CB başında tamponu çalışma alanına kopyalamasıdır; kopya 5.3'te ölçülen çevrime dahildir.

**Sözleşme** (her arka uç için aynı):

| # | Konu | Kural |
|---|---|---|
| 1 | Gönderme | `submit`'i yalnızca `l1-ul` çağırır; bloklamaz, bellek ayırmaz. `false`: hiçbir CB alınmadı, tamamlanma gelmez. `LdpcJob` dizisinde boş yer yoksa `l1-ul` bunu `false` sayar; yer, `on_done` çalışınca geri verilir |
| 2 | Tamamlanma | Kabul edilen her iş için tam bir kez `completion->execute(on_done, üretici)`; süre sınırı, iptal ve arka uç hatasında da. Üretici, son CB'yi bitiren işçinin numarasıdır (5.4). Arka ucun tüm yazmaları `on_done`'dan önce görünür (release/acquire). **İşçi, CB'si için `complete_one` çağırdıktan sonra işe, LLR'lere ve bloka dokunmaz**: son çağrıyla `LdpcJob` geri verilebilir. `status`, `iterations` ve `cbs_left` bu yüzden ondan önce yazılır |
| 3 | Süre | Yineleme sınırını arka uç seçmez: `iteration_limit`'i her CB'nin ve her yinelemenin başında okur. Hiçbir CB, bilinen hızla `deadline_ns`'ten sonra bitecek bir yinelemeye başlamaz; başlatma koşulu 5.4 kural 5'tedir, başlatılmayan CB `NotDecoded` olur. Yavaşlama son yinelemenin içinde başlarsa o yineleme `deadline_ns`'i en çok 35 µs aşar (hesap, 5.4); sonuç yine olağan yoldan bildirilir |
| 4 | İptal | `cancel`, her CB ve her yineleme öncesinde (yarıda bırakılamayan hesapta hesaptan önce) okunur. Tamamlanma yine gelir. Önündeki işler de iptal edilmişse (Stop) tamamlanma en geç 300 µs'de gelir (6.4). Yalnız bir iş iptal edilirse, önündeki işlerin CB'leri bitince gelir |
| 5 | Sorumluluk | Arka uç RNTI, HARQ kaydı, `pusch_due`, `harq_release`, Stop ve `BufferRef` bilmez. Bunların sahibi `l1-ul`'dur; `pusch_due` ona `deadline_ns`, `harq_release`, süreç yenileme ve Stop `cancel` olarak ulaşır |
| 6 | Grup | 1–16 CB; önceki iletimde çözülmüş CB'ler konmaz. CB'ler arasında sıra varsayılmaz |
| 7 | Sınırın yükseltilmesi | `l1-ul`, iş sürerken `iteration_limit`'i yükseltebilir, düşüremez. Süren CB yeni sınırı bir sonraki yinelemede görür; başlamamış CB onunla başlar; eski sınırında bitmiş CB yeniden çözülmez. Anlamı `CudaL1`'in `UlControl` sözcüğüyle aynıdır (`orin-nx.md` 4.7) |
| 8 | Bellek sıraları | `iteration_limit` ve `cancel`: `l1-ul` `store(release)`, işçi `load(acquire)`; ilk değerleri `submit`'ten önce yazılır ve kuyruğun yayımıyla görünür olur. `cbs_left`: ilk değer aynı biçimde; işçi `fetch_sub(1, release)`, `l1-ul` `load(acquire)`. `cbs_left` tamamlanma sayacı değildir, onun işi `JoinCounter`'ındır |

`l1-ul`, sonucu arka uçtan bağımsız olarak şöyle bildirir (ilk uyan satır):

| İşin sonucu | `CrcEntry` |
|---|---|
| `cancel` konmuş | `NotProcessed`, `tb_ok = false`, `RxData` yok; CB durumlarına bakılmaz |
| `submit` `false` döndü ya da `NotDecoded` CB var | `Present`, `tb_ok = false`, `deadline_hit = true`; LLR'ler ve çözülmüş CB'ler korunur |
| `CrcFail` var ya da (C > 1) TB CRC tutmadı | `Present`, `tb_ok = false` |
| Tüm CB'ler `Ok` ve (C > 1) TB CRC tuttu | `Present`, `tb_ok = true`; ardından `RxData` |

Sanal çağrı iş başınadır: bir `submit`, bir tamamlanma (UL slotunda en çok 8'er). CB, satır veya LLR başına sanal çağrı yoktur; 5.4'teki sürelere yük eklemez.

**Rate matching** ([212] 5.4.2):

| RV | k0 BG1 | k0 BG2 |
|---|---|---|
| 0 | 0 | 0 |
| 1 | ⌊17·N_cb/(66·Z_c)⌋·Z_c | ⌊13·N_cb/(50·Z_c)⌋·Z_c |
| 2 | ⌊33·N_cb/(66·Z_c)⌋·Z_c | ⌊25·N_cb/(50·Z_c)⌋·Z_c |
| 3 | ⌊56·N_cb/(66·Z_c)⌋·Z_c | ⌊43·N_cb/(50·Z_c)⌋·Z_c |

- LBRM iş bölümü ([212] 5.4.2.1):

| Kim | Ne |
|---|---|
| L2 | TBS_LBRM'i UE yapılandırması değiştiğinde bir kez hesaplar ve `tbs_lbrm_bytes` ile verir. Girdiler: katman üst sınırı (`maxMIMO-Layers`, yoksa UE yeteneği; DL'de en çok 4), hücredeki herhangi bir BWP'de `qam256` varsa Q_m = 8, yoksa 6; R = 948/1024; N_RE = 156·n_PRB,LBRM; n_PRB,LBRM yapılandırılmış en büyük BWP'den (51 PRB → 66, 106 PRB → 107; Tablo 5.4.2.1-1). Bu değerler yalnızca RRC'de bilinir |
| L1 | C'yi bulur; N_ref = ⌊TBS_LBRM/(C·2/3)⌋, N_cb = min(N, N_ref) |

  - DL: I_LBRM her zaman 1 ([212] 7.2.5); `tbs_lbrm_bytes = 0` ise `InvalidPdu`.
  - UL: I_LBRM yalnızca `rateMatching = limitedBufferRM` ise 1 ([212] 6.2.5); aksi halde L2 `tbs_lbrm_bytes = 0` verir ve N_cb = N.
  - Örnek (hesap, 1 katman, Q_m = 8, 106 PRB): TBS_LBRM = 122976 bit; C = 13'te N_cb = 14189.
- Bit serpiştirme satır/sütun: E/Q_m sütun, Q_m satır ([212] 5.4.2.2). Çekirdekler (AVX2, NEON): DL'de bitler paketli kalır; 4 bitlik (skalerde 8 bitlik) tabloyla Q_m aralığa yayılıp birleştirilir. UL'de LLR için `int8` transpoze (Q_m = 2, 4, 6, 8 ayrı çekirdek).
- HARQ toplama: Bir konuma düşen LLR'ler gönderim sırasıyla (e_k, k artan) tek tek eklenir ve her toplamada [−128, 127]'ye doyurulur; ilk iletimde başlangıç 0'dır, alınmayan ve dolgu konumları 0 kalır.

### 4.2 Polar ve kısa blok

**Kodlayıcı** (PBCH, PDCCH; testte UCI): güvenilirlik dizisi [212] Tablo 5.3.1.2-1, giriş serpiştirme I_IL, bit paketli kelebek (N ≤ 512, DL); alt blok serpiştirme ve bit seçimi [212] 5.4.1.

| Kanal | n_max | I_IL | I_BIL | n_PC | n_PC^wm | Kaynak |
|---|---|---|---|---|---|---|
| PBCH | 9 | 1 | 0 | 0 | 0 | [212] 7.1.4, 7.1.5 |
| PDCCH | 9 | 1 | 0 | 0 | 0 | [212] 7.3.3, 7.3.4 |
| UCI, 18 ≤ K ≤ 25 (K = A + 6) | 10 | 0 | 1 | 3 | E − K + 3 > 192 ise 1, değilse 0 | [212] 6.3.1.3.1, 6.3.1.4.1 |
| UCI, K > 30 (K = A' + 11) | 10 | 0 | 1 | 0 | 0 | [212] 6.3.1.3.1, 6.3.1.4.1 |

Parite biti konumları ([212] 5.3.1.2). Q_I, |Q_I| = K + n_PC en güvenilir konumdur:
- n_PC − n_PC^wm tanesi: Q_I'nin en az güvenilir konumları.
- n_PC^wm tanesi: Q_I'nin **en güvenilir K konumu** içinde satır ağırlığı en küçük olan; eşitlikte en güvenilir olan. Arama, en az güvenilir n_PC konumu kapsamaz. Konum j'nin satır ağırlığı 2^(j'nin ikili yazımındaki 1 sayısı)'dır (G_N'nin j. satırı; hesap).

Tablo 5.3.1.2-1 V17.13.0'dan betikle ayrıştırıldı: 0…1023'ün permütasyonudur, V15.9.0'daki tabloyla 1024/1024 aynıdır.

**Çözücü** (üretimde yalnız UCI, A ≥ 12; S2'de PBCH ve DCI de): CRC yardımlı, LLR tabanlı ardışık iptal liste (SCL) [SCL]. Çağıran, beklenen CRC kalanını verir: UCI ve PBCH'te 0, DCI'da crc(24 bir ‖ K − 16 sıfır ‖ 16 bitlik RNTI) ([212] 7.3.2).

| Konu | Karar |
|---|---|
| Liste boyu | L = 8 |
| Veri düzeni | LLR `int8`; yollar bitişik 8 şerit; g/f işlemleri vektör boyunca (AVX2 32, NEON 16 şerit) |
| Yol ölçütü | `int16`, normalize edilir |
| Özel düğümler | Rate-0, rate-1, tekrar, çift tekrar (yalnız son iki bit bilgi) ve tek parite düğümleri tek adımda |
| Parite biti | n_PC = 3 iken yol içinde hesaplanır; yol elemede kullanılır |
| n_max | 10 ([212] 6.3.1.3) |

**Kısa blok (3 ≤ K ≤ 11):** [212] Tablo 5.3.3.3-1'de M₁…M₅ sütunları 32 satırda 32 farklı desen verir (tablo ayrıştırılarak doğrulandı). Bu yüzden satır permütasyonundan sonra 32 noktalı Hadamard dönüşümü kullanılır; M₀ işareti, M₆…M₁₀ en çok 2⁵ = 32 maskeyi verir. Yük: 32·32·5 = 5120 toplama (hesap). K = 1 ve 2: [212] 5.3.3.1, 5.3.3.2.

### 4.3 CRC, karıştırma, modülasyon

- **CRC** ([212] 5.1: 24A, 24B, 24C, 16, 11, 6): x86-64'te 256 bitlik `VPCLMULQDQ`, aarch64'te 128 bitlik polinom çarpımı (uzantı bayrağı `orin-nx.md`'de) ile katlama, ardından 128 bite indirgeme ve Barrett indirgeme; yöntem [CRC]. Ayrı tablo yolu yoktur: tablo yalnız birkaç baytlık girdide ve birkaç nanosaniye hızlıdır (`phy_crc_bench`). Katsayılar derleme anında (`constexpr`) polinomdan üretilir.
- **Gold dizisi** ([211] 5.2.1): x1 ve x2, istenen konuma (N_C = 1600 dahil) `gold_tables.h`'deki tablolarla atlar: konumun her baytı bir basamaktır, dizi başına 5 × 256 adet D^n mod P(D) katsayısı vardır, sıfır olmayan her bayt en çok bir adımdır. x1(1600…) herkes için ortak ve önceden hesaplıdır. İlk 64 bayt 64 bitlik sözcüklerle, kalanı c(n)'nin 62. dereceden çarpım özyinelemesiyle (uzaklıklar 8, 16, …, 256 katı) bayt bayt üretilir; döngüyü derleyici vektörler.
- **Karıştırma:** DL'de paketli bitlerde XOR; UL'de LLR işaret çevirme.
- **Modülasyon:** Q_m bitlik indeksle tablo; `cf32` çıkış, güç ölçeği tabloya gömülü.
- **Demodülasyon:** tam max-log, `float` hesap, en yakına yuvarlama, `int8`'e ±127'de kırpma; ölçek 4 (`kLlrScale`, `phy/common/llr.h`).

### 4.4 Referans gerçeklemeler

`/tests/reference` altında Python ile yavaş, kayan noktalı, doğrudan standart formüllerinden yazılmış ikinci gerçekleme tutulur (LDPC BP, Polar SC, tüm TX zinciri). Bunu üretim kodunu yazandan **farklı** bir geliştirici yazar. Bu ikinci gerçekleme, Bölüm 8.1'deki dış referansların yerine geçmez.

---

## 5. Hesap yükü

### 5.1 Zaman bütçesi

Slot 0,5 ms. L1'in ortalama işi 0,5 ms'yi aşamaz; ayrıca aşağıdaki son tarihler vardır. Bölüm 5'teki tüm hedefler, 12 CPU yüklüyken sürdürülebilen frekansta geçerlidir: P 2,1 GHz, E 1,5 GHz (`platform.md` 2.2).

| Son tarih | Hedef | Dayanak |
|---|---|---|
| DL slotu, tüm mesajlar geldikten sonra | `CpuL1`: ≤ 200 µs (40 MHz), ≤ 100 µs (20 MHz). `CudaL1`: uyanma dahil ≤ 220 µs, yedek kipte ≤ 280 µs (ikisi) | hedef; 6.4 |
| DL mesajlarının L1'e geliş zamanı | olağan T(n) − 1250 µs; son an T(n) − 490 µs; `CpuL1`'de 20 MHz'te T(n) − 390 µs, `CudaL1`'in yedek kipinde T(n) − 550 µs | hesap; 6.4 |
| PUCCH sonucu, örnek varışından sonra | ≤ 150 µs (≤ 10 kaynak); hedef tik u + 2, kesin sınır tik u + 3 | hedef; 5.4 |
| PUSCH üzerindeki UCI | hedef tik u + 2, kesin sınır tik u + 3; LDPC beklenmez | hedef; 5.4 |
| PUSCH sonucu, örnek varışından sonra; tüm iletimler | en geç `UlTtiRequest.pusch_due` tiki: 2000 µs − d | hesap; 5.4 |
| PRACH sonucu, örnek varışından sonra | ≤ 200 µs; en geç tik u + 2 | hedef; 5.4 |

u: UL slotu; d: slot sonundan örneklerin L1'e varışına kadar geçen süre, ≤ 150 µs (`platform.md` 2.6). İncelenen belgelerde gNB için UL çözme süresi sınırı bulunmadı; sınır zamanlayıcı çizelgesinden türetilir (5.4). UE tarafı süreleri N1 = 10/13 sembol, N2 = 12 sembol (yetenek 1, μ = 1; [214] 5.3, 6.4) L2 çizelgeleyicisini bağlar.

### 5.2 Slot başına iş (hesap)

Varsayım: tüm PRB'ler, 256QAM, R = 948/1024. DL S = 1, L = 13; UL L = 14; pos1.

| Blok | Formül | 20 MHz | 40 MHz |
|---|---|---|---|
| (I)FFT, 14 sembol | 14·5N·log₂N gerçek işlem | 515 288 | 1 138 095 |
| Örnek dönüştürme, CP | fs·0,5 ms örnek | 11 520 | 23 040 |
| SDR veri hızı, tek yön, `cs16` | fs·4 bayt | 92,2 MB/s | 184,3 MB/s |
| **DL** TB+CB CRC | A + 24·(C+1) bit | 50 352 (C = 6) | 104 832 (C = 13) |
| DL LDPC kodlama (4 satır) | 76·Z_c·C bit-XOR | 175 104 | 379 392 |
| DL rate matching, karıştırma | G bit | 53 856 | 111 936 |
| DL modülasyon | G/Q_m RE | 6 732 | 13 992 |
| **UL** DMRS LS kestirim | 2·6·N_RB RE | 612 | 1 272 |
| UL eşitleme | 12·12·N_RB RE | 7 344 | 15 264 |
| UL demodülasyon, ters karıştırma, ters RM | G LLR | 58 752 | 122 112 |
| UL LDPC çözme, ilk iletim | 76·Z_c·C·8 kenar mesajı | 1,63 M (C = 7) | 3,27 M (C = 14) |
| UL LDPC çözme, en kötü (tüm satırlar) | 316·Z_c·C·8 | 6,80 M | 13,59 M |
| **PRACH** A2, N_CS = 46 | 5N·log₂N + 22·5·512·9 | 543 686 | 588 173 |
| PRACH A2, N_CS = 0 (64 kök) | 5N·log₂N + 64·5·512·9 | 1 511 366 | 1 555 853 |
| **PUCCH** F2, 3–11 bit | 32·32·5 toplama | 5 120 | 5 120 |
| PUCCH F2, Polar, N = 512 | L·N·log₂N, L = 8 | 36 864 | 36 864 |

TBS, C ve Z_c hesabı [214] 5.1.3.2 ve [212] 5.2.2'ye göredir. Hesap işlevi [104] Ek A'daki FRC yükleriyle doğrulandı: A3-11 1320, A3-12 2792, A3-13 5768, A4-11 8968, A4-12 18960, A4-13 38936, A5-12 24576, A5-13 50184, A9-3 18432, A9-4 81976 bit (10/10 eşleşti).

UL LDPC çözme baskın bloktur. 7D1S2U'da 5 ms'de yalnızca 2 UL slotu vardır.

### 5.3 Ön ölçüm (2026-12-23)

Koşul: i7-1355U, çekirdek 6.8.0-149-generic, `intel_pstate`, yönetici `powersave`, EPP `performance`, frekans sabitlenmedi. Derleme `g++ -O3 -march=x86-64-v3 -mtune=alderlake -std=c++20`. Kaynaklar depoda değildir; kapasite kestirimi içindir, kabul ölçümü değildir.

Frekanstan bağımsızlık: her ölçümün hemen ardından 8000 bağımlı `xor` (8000 çevrim) süresi ölçülür; oran, çekirdek çevrimini verir. 2,1 / 1,5 GHz süreleri hesaptır: çevrim / frekans.

**Makine yükü** (`uptime`, 1/5/15 dk): LDPC ölçümü 0,60 / 2,36 / 4,51 → 1,20 / 2,46 / 4,53; FFT 1,16 / 2,22 / 4,31 → 1,06 / 2,14 / 4,26; 7 yineleme ve komşu yük ölçümleri 1,32 / 2,98 / 3,74 → 4,65 / 3,62 / 3,93 (komşu yük dahil); `iter3` 1,35 / 2,73 / 3,57. LDPC ölçümünün hemen sonrasında ve FFT ölçümünün hemen öncesinde %20'den çok CPU kullanan başka süreç yoktu (`top`).

**FFT:** `taskset -c 2 ./fft2`, `taskset -c 7 ./fft2`; FFTW 3.3.8 tek duyarlıklı, `FFTW_PATIENT`, 14 × N noktalı karmaşık FFT, 8000 tekrar, ortanca:

| N | P (CPU 2) | P, 2,1 GHz | E (CPU 7) | E, 1,5 GHz |
|---|---|---|---|---|
| 768 | 27,6 bin çevrim | 13 µs | 54,7 bin çevrim | 36 µs |
| 1024 | 36,6 | 17 µs | 74,6 | 50 µs |
| 1536 | 65,8 | 31 µs | 130,8 | 87 µs |
| 2048 | 76,5 | 36 µs | 172,2 | 115 µs |

**LDPC taslak çekirdeği:** `IT=8 GAP=0 N=2500 ./ldpc5 5 0 2 6 7 10 11` (IT = 6, 5, 4 için aynı; IT = 7 işçi CPU'ları 0, 6, 7, 10, 11 ile; ana thread CPU 5); BG1, Z_c = 384, erken durdurma yok, sürekli 14 CB'lik TB'ler. CB başına ortanca, aynı türdeki çekirdeklerin en kötüsü, bin çevrim, P / E:

| Etkin satır (kenar) | HARQ tamponu | 8 yineleme | 7 | 6 | 5 | 4 |
|---|---|---|---|---|---|---|
| 4 (76): 0–3 | RV 0 | 77 / 135 | 69 / 122 | 62 / 108 | 55 / 96 | 44 / 82 |
| 27 (202): 0–3, 13–35 | + RV 2 | 166 / 296 | 149 / 263 | 127 / 230 | 107 / 196 | 88 / 162 |
| 37 (248): 0–3, 13–45 | + RV 3 | 195 / 355 | 172 / 315 | 149 / 273 | 127 / 234 | 103 / 193 |
| 46 (316): tümü | + RV 1 | 248 / 438 | 217 / 386 | 193 / 337 | 158 / 286 | 130 / 234 |

8 yinelemede CB süresi 2,1 / 1,5 GHz'te (hesap): 37 / 90, 79 / 197, 93 / 237, 118 / 292 µs.

**Üretim çözücüsü** (`src/phy/ldpc/cpu`, `release`; `taskset -c 2 ldpc_decoder_tables cycles 2 - 0.5`, `taskset -c 10 ldpc_decoder_tables cycles - 10 0.5`): BG1, Z_c = 384, CRC her yinelemede, erken durdurma yok, tek işçi. Bin çevrim, CPU 2 / CPU 10:

| Etkin satır | 8 yineleme | 7 | 6 | 5 | 4 |
|---|---|---|---|---|---|
| 4 | 67 / 101 | 58 / 90 | 51 / 76 | 43 / 65 | 35 / 52 |
| 27 | 132 / 216 | 115 / 189 | 101 / 162 | 84 / 136 | 69 / 109 |
| 37 | 154 / 256 | 135 / 223 | 119 / 191 | 100 / 161 | 80 / 127 |
| 46 | 194 / 319 | 172 / 280 | 147 / 240 | 124 / 200 | 100 / 160 |

**Maliyet modelinin sınanması.** `./calib3 0 60`, `./calib3 2 60` (P; kardeş HT'de `pause` döngüsü), `./calib3 7 40`, `./calib3 10 40` (E). Aynı çekirdek, tek CPU; noktalar karışık sırayla ölçülür, değer %10'luk dilimdir. Makine başka derlemelerle yüklüydü (1 dk yük 16–19); P köşeleri boş makinedeki yukarıdaki tabloyla %1 içinde aynıdır (K ve A).

Üç köşe kümesi: **K** çekirdek satırlar, **H** çekirdek + en yüksek dereceli genişletme satırlarının üçte biri, **A** tüm satırlar. Satır / kenar BG1'de 4 / 76, 18 / 179, 46 / 316; BG2'de 4 / 36, 16 / 99, 42 / 197. *Sapma*: 5.4'teki modelin, altı köşe ölçümünden yaptığı kestirimin köşe olmayan noktalardaki hatası. Noktalar, UL'de gerçekten oluşan kümelerdir (6–106 PRB, 28 MCS, dört RV birleşimi): BG1'de 32, BG2'de 30 küme · 4–8 yineleme. Köşeler bin çevrim, P / E:

| BG | Z_c | K, 4 yin. | H, 4 | A, 4 | K, 8 yin. | H, 8 | A, 8 | Sapma P: ort. / en büyük | Sapma E: ort. / en büyük | Yalnız kenar sayısıyla en büyük, P / E |
|---|---|---|---|---|---|---|---|---|---|---|
| 1 | 384 | 44 / 71 | 83 / 136 | 130 / 225 | 77 / 122 | 156 / 252 | 250 / 434 | %0,4 / %1,5 | %0,5 / %1,8 | %3,1 / %2,3 |
| 1 | 192 | 24 / 35 | 44 / 68 | 70 / 114 | 42 / 59 | 83 / 126 | 134 / 218 | %0,3 / %1,1 | %0,7 / %2,1 | %2,5 / %2,2 |
| 1 | 96 | 13 / 18 | 24 / 37 | 39 / 62 | 23 / 32 | 46 / 68 | 76 / 120 | %1,2 / %4,3 | %0,6 / %2,4 | %3,3 / %3,6 |
| 2 | 384 | 23 / 38 | 44 / 77 | 76 / 135 | 36 / 57 | 80 / 135 | 144 / 252 | %0,2 / %0,7 | %0,6 / %2,1 | %1,9 / %2,4 |
| 2 | 192 | 12 / 19 | 23 / 40 | 41 / 72 | 19 / 29 | 42 / 71 | 77 / 135 | %0,6 / %1,7 | %0,8 / %4,1 | %2,2 / %3,7 |
| 2 | 96 | 6 / 10 | 12 / 20 | 22 / 39 | 10 / 16 | 23 / 36 | 43 / 74 | %0,6 / %2,6 | %2,2 / %6,5 | %2,1 / %7,2 |

Köşeler CPU 0 ve 7'nin değeri, sapmalar CPU 0 ile 2'nin ve CPU 7 ile 10'un kötüsüdür. E çekirdeği burada yukarıdaki tablodan %1–13 az çevrim harcar: orada her kümede iki işçi aynı anda çözer.

**Komşu E çekirdeklerinin etkisi.** CPU 8–11 bir L2'yi paylaşır, CPU 4–7 başka bir L2'yi. 8 yinelemede çevrim çarpanı:

| Yük | CPU 6–7 | CPU 10–11 | Kaynak |
|---|---|---|---|
| CPU 8 ve 9'da derleme | ≤ 1,04 | 1,11 | `platform.md` 2.4, A.9 |
| CPU 4 ve 9'da sürekli LDPC çözme (`IT=8 GAP=0 N=60000 ./ldpc5 8 4 9`) | 1,21–1,24 | 1,21–1,24 | ön ölçüm |
| CPU 4, 8, 9'da sürekli 256 KB `memcpy` (`./memload 4 8 9`) | 1,41–1,49 | 2,0–2,1 | ön ölçüm |

CPU 0'ın çevrimi 5 işçili iki ön ölçümde en çok %3 değişti. CPU 0 ölçümde yalıtılmamıştı: 6 işçili ilk koşuda üç değeri %8–53 yüksek çıktı ve kullanılmadı.

**Yineleme sayısının hata oranına etkisi:** `./iter3 2 7.5 7.0 2.0 1.5 1.0` (CPU, ardından SNR listesi, dB). `iter3.cpp`, `ldpc5.cpp` ile aynı çözücü çekirdeğini kullanır: BG1, Z_c = 384, ofset min-sum. Tümü sıfır kod sözcüğü BPSK + AWGN ile gönderilir, LLR `int8`'e 4 kat ölçekle nicemlenir, iletim başına 24·Z_c bit (R = 22/24) alınır, RV başlangıç sütunları 0, 33, 56, 17'dir. Nokta başına 400 blok, sabit tohum; blok 1…8 yinelemeyle ayrı ayrı çözülür. BLER:

| Tampon (etkin satır) | SNR (dB) | 8 yineleme | 7 | 6 | 5 | 4 |
|---|---|---|---|---|---|---|
| RV 0 (4) | 7,0 | 0,045 | 0,122 | 0,365 | 0,728 | 0,985 |
| RV 0 (4) | 7,5 | 0 | 0 | 0,003 | 0,007 | 0,090 |
| RV 0 + 2 (28) | 1,0 | 0,405 | 0,848 | 0,995 | 1 | 1 |
| RV 0 + 2 (28) | 1,5 | 0 | 0 | 0,040 | 0,685 | 1 |
| RV 0 + 2 (28) | 2,0 | 0 | 0 | 0 | 0 | 0,507 |
| RV 0 + 2 + 3 (37) | 1,0 | 0 | 0 | 0 | 0,003 | 0,770 |
| Tümü (46) | 1,0 | 0 | 0 | 0 | 0 | 0,020 |
| Tümü (46) | 1,5 | 0 | 0 | 0 | 0 | 0 |

Sonuç: ilk iletim 8 yineleme ister. Birleştirilmiş yeniden iletimde 6 yineleme, yalnız 28 satırda ve 1,0–1,5 dB'de kayıp verir (0,5 dB'den az); bu aralık ilk iletimin eşiğinin (≈ 7 dB) en az 5,5 dB altındadır. 37 ve 46 satırda ölçülen noktalarda 8 ile 6 arasında fark yoktur.

### 5.4 Süre hedefleri ve LDPC işçi düzeni

Bu bölüm `CpuL1`'in (6.5) i7-1355U'daki düzenidir.

**Blok hedefleri** (40 MHz; P 2,1 GHz, E 1,5 GHz). Ölçülen değer 5.3'ten, kalanlar hedeftir:

| Blok | CPU türü | Hedef | Bin çevrim | Ölçülen kısım |
|---|---|---|---|---|
| OFDM modülasyon, 14 sembol, `cs16` dönüşümü dahil | P | ≤ 50 µs | 105 | FFT 31 µs |
| PDSCH (CRC'den ızgaraya) | P | ≤ 100 µs | 210 | — |
| PDCCH, DCI başına | P | ≤ 8 µs | 17 | Aşağıda |
| SSB (kodlama dahil) | P | ≤ 20 µs | 42 | Aşağıda |
| OFDM demodülasyon | E | ≤ 130 µs/slot, ≤ 10 µs/sembol | 195 / 15 | FFT 87 µs/slot |
| PUSCH kestirim + eşitleme + demodülasyon | P | ≤ 80 µs | 168 (hesap: 11 çevrim/RE) | — |
| Ters RM + HARQ birleştirme | P | İlk iletim ≤ 60 µs, yeniden iletim ≤ 27 µs | 126 / 57 (hesap: RM_i, aşağıda) | 119 / 52 bin çevrim (`phy_rate_match_bench`, CPU 2, 4 koşunun ortancası) |
| LDPC çözme, C = 14 | 1 P + 4 E | `pusch_due` tikine kadar | aşağıda | CB başına çevrim |
| TB CRC, birleştirme, bildirim | P | ≤ 30 µs | 63 | — |
| PUCCH F0/F1/F2, kaynak başına | P | ≤ 10 µs; UCI'de A ≤ 64 ve E ≤ 288 için, Polar çözmenin payı ≤ 8 µs. Daha uzun UCI hedef dışıdır | 21 | — |
| PRACH, 22 kök | E | ≤ 150 µs | 225 | A2 97, B4 109 bin çevrim (40 MHz, 1 RX, `taskset -c 10 phy_prach_bench`) |

- DL toplamı, 2 DCI ve SSB ile: 50 + 100 + 16 + 20 = 186 µs ≤ 200 µs.
- PDSCH hedefi, serpiştirmesiz DL tip 1 tahsis içindir. Ölçülen en ağır durumlar (40 MHz, 8 `reserved`, CPU 2): serpiştirmeli 13 sembol 84–146 µs, 14 sembol 102–164 µs; her ikinci RB'yi alan bitmap 77–119 µs. L2 bunları üretmez (`ran-protocols.md` 2.4).
- UL ön ucu (`l1-ul`): 10 (son sembol) + 37 (uyanma) + 10·n + 80 + Σ RM_i µs (n ve RM_i: aşağıda; tam bantta Σ RM_i ilk iletimde 60, yeniden iletimde 27 µs); ardından LDPC, sonra 30 + 37 µs bildirim.
- 20 MHz'te PUCCH ve PDCCH dışındaki hedefler bu değerlerin yarısıdır.

**SSB ve PDCCH ölçümü** (40 MHz, `release`; `taskset -c 2 phy_ssb_bench`, `taskset -c 2 phy_pdcch_bench`; çevrim ortancası, PDCCH'de DCI başına; süre hesaptır: çevrim / 2,1 GHz):

| Durum | Bin çevrim | 2,1 GHz'te | Hedef |
|---|---|---|---|
| SSB | 4,9 | 2,3 µs | 20 µs |
| PDCCH, AL ≤ 8 | ≤ 6,8 | 3,2 µs | 8 µs |
| PDCCH, AL 16, 1 sembol | ≤ 10,5 | 5,0 µs | 8 µs |
| PDCCH, AL 16, 3 sembol, geniş bant DMRS (`allContiguousRBs`; bugün kullanılmıyor) | 15,5 | 7,4 µs | 8 µs |

**UL son teslim anı** (hesap). L = `dl_lead_slots` = 2; tik k, T(k) + d'de gelir ve slot k + L + 1'i çizelgeler. Bir PUSCH'un sonucu, zamanlayıcı aynı HARQ sürecinin yeniden iletim iznine karar verene kadar gerekir:

- UL slotu u'nun yeniden iletimi u + 10'dadır (aynı UL slotu, sonraki periyot; `ran-protocols.md` 2.3).
- İznin son DCI slotu u + 10 − 2'dir. K2 = 1 geçersizdir: 2 sembollük PDCCH'ten sonra slotta 428 µs kalır, T_proc,2 463,8 µs'dir ([214] 6.4).
- Karar tiki k* = u + 10 − 2 − (L + 1) = u + 5.

| UL slotu u | Yeniden iletim | Son DCI slotu | Karar tiki k* | Örnek varışı | Süre |
|---|---|---|---|---|---|
| 8 | 18 | 16 | **13** | T(9) + d | 2000 µs − d ≥ 1850 µs |
| 9 | 19 | 17 (S) | **14** | T(10) + d | 2000 µs − d ≥ 1850 µs |

- Slot 18'in izinlerine tik 13 karar verir. Slot 9'un sonucu T(13)'e, yani 1350 µs içinde yetişirse bu kararda da kullanılır; yetişmezse süreç meşgul sayılır ve slot 18 başka süreçle doldurulur.
- DDDSU'da u + 5 için karar tiki u'dur, yani PUSCH'tan öncedir; yeniden iletim yine u + 10'a düşer ve süre aynıdır. `dl_lead_slots = 1`'de süre 500 µs uzar.
- L2, k*'ı kendi K2 tablosundan hesaplar ve `UlTtiRequest.pusch_due` ile verir. L1 sabit süre varsaymaz.

**LDPC'yi beklemeyen sonuçlar.** Hedef tik u + 2'dir; DL HARQ süreçleri ve RAR bu tikte kullanılır (`ran-protocols.md` 2.3, 2.6). Örnek varışından tik u + 2'ye en az 350 µs, tik u + 3'e en az 850 µs vardır (hesap: 500 ve 1000 − 150; d her tikte 0–150 µs arasında değişir).

`l1-ul`'un sırası: `harq_release` → PUCCH (her kaynak bitince yazılır) → tüm PUSCH'ların kestirimi, demodülasyonu ve UCI çözmesi (3.3, adım 1–10) → ortak yineleme planı (kural 4) → ters RM, HARQ birleştirme ve `submit` (adım 11–12). Böylece UCI, hiçbir TB'nin ters RM'sini beklemez.

n: slottaki PUCCH ile UCI'lı PUSCH sayısının toplamı. Bir UE'nin UCI'si PUSCH'taysa PUCCH'i yoktur (`ran-protocols.md` 2.3), bu yüzden n ≤ `max_ue` = 32. UCI çözme hedefi her ikisinde ≤ 10 µs'dir (A ≤ 64, E ≤ 288; yukarıdaki tablo). w: uyanma. Hazır olma, örnek varışından, µs (hesap):

| Sonuç | Formül | n = 4, w = 37 | n = 32, w = 37 | n = 32, w = 150 |
|---|---|---|---|---|
| PUCCH | 10 + w + 10·n | 87 | 367 | 480 |
| PUSCH üzerindeki UCI | 10 + w + 10·n + 80 | 167 | 447 | **560** |
| PRACH (`l1-rx`, F75) | 10 + w + 150 | 197 | 197 | 310 |

- **PUCCH ve PUSCH üzerindeki UCI için kesin sınır tik u + 3'tür:** en kötü durumda pay 850 − 560 = 290 µs. PRACH'in kesin sınırı u + 2'dir (310 ≤ 350).
- Tik u + 2'ye yetişmeyen `UciEntry` tik u + 3'te kullanılır. L2 bunu DTX saymaz: her PDU için tam bir `UciEntry` gelir (6.2), o ana kadar süreç meşguldür.
- Bedeli (hesap): slot 0–3'ün DL süreci slot 13 yerine 14'te, slot 4–7'ninki 14 yerine 15'te yeniden kullanılır; aynı anda dolu süreç 11'den 12'ye çıkar, 16'yı aşmaz.

İşçiler F60'tır; CPU 0'da `l1-ul`, CPU 6'da `l1-rx` süren çözmeyi anında keser. Önceki slotun çözmesi bu yüzden PUCCH ve PRACH'i geciktirmez.

**Sonuç: 8 tam yineleme sığar.** Zaman adımlı (1 µs) hesap; girdiler: 5.3 çevrimleri, P 2,1 / E 1,5 GHz, 1P+4E, aşağıdaki ortak plan, atama, bekleme ve süre kuralları (plan ve atama her uyanmayı 37 µs sayar), d = 150 µs, iki UL slotunda da 14 CB (20 MHz: 7), 256QAM, tüm PRB'ler. Kesintiler: slot 9'da CPU 6'da OFDM (sembol başına ≤ 10 µs) ve ardından PRACH, CPU 0'da slot 9'un ön ucu. *Olağan*: n = 4. *Ağır*: n = 32. Süreler örnek varışından, µs; pay 1850 µs'ye göre:

| İki slottaki yük | Her uyanma | 20 MHz, slot 8 / 9 | Pay | 40 MHz, slot 8 / 9 | Pay |
|---|---|---|---|---|---|
| İlk iletim (4 satır), olağan | 37 | 368 / 353 | 1482 | 759 / 546 | 1091 |
| 4. iletim (46 satır), olağan | 37 | 672 / 594 | 1178 | 1119 / 1259 | 591 |
| 4. iletim, ağır | 37 | 1110 / 985 | 740 | 1455 / 1563 | **287** |
| 4. iletim, ağır; CPU 8–9 yüklü, CPU 10–11 × 1,11 | 37 | 1110 / 985 | 740 | 1556 / 1604 (8 / 7 yineleme) | 246 |
| 4. iletim, ağır; CPU 10–11 × 1,20 | 37 | 1110 / 985 | 740 | 1568 / 1618 (8 / 7 yineleme) | 232 |
| 4. iletim, olağan | 150 | 967 / 877 | 883 | 1392 / 1598 | 252 |
| 4. iletim, ağır | 150 | 1449 / 1241 | 401 | 1794 / 1844 (slot 9'un 3 CB'si süre sınırında kesilir, kural 5) | 6 |

- 37 µs, futex uyandırmanın p99,9 değeridir (`platform.md` 2.4); 150 µs, `platform.md` 2.7'nin kabul ettiği en büyük gecikmedir ve hesapta her uyanmaya birden uygulanır.
- Son satırda plan 8 / 8 verir, çünkü uyanmayı 37 µs sayar. Her uyanma gerçekte 150 µs olunca slot 9'un üç CB'si süre sınırında kesilir; hiçbiri 4 yinelemenin altında kalmaz.
- 40 MHz'te ilk iletimde slot 8'in çözmesi, slot 9'un ön ucu CPU 0'da başladıktan sonra biter; bildirimi ön ucun bitmesini bekler. 759 µs bundandır.
- Hesaba giren `l1-ul` işleri: ön uç, plan (denetim başına 1,3 µs), TB başına ters RM (RM_i, aşağıda) ve gönderme, tamamlanmada 30 µs TB CRC ve bildirim (CPU 0'daki işçiyi keser). 20 MHz'te ön uç bütçeleri yarıdır.
- **CPU 8–9 yüklüyken** CPU 10–11 yavaşlar (5.3). Atama ölçülen hıza dayanır (aşağıda): iş CPU 0, 6 ve 7'ye kayar. Hız öğrenilmeseydi plan 8 / 8 seçer, × 1,20'de slot 9'un bir CB'si kesilirdi (hesap).
- **Dört E işçisi birden yavaşlarsa** kaydırılacak yer yoktur; ortak plan sınırı indirir (40 MHz, iki slotta 4. iletim; slot 8 / 9; eski kural: tek TB'ye göre sınır, sığmayan CB başlatılmaz):

| Yük | n, uyanma | Eski kural | Ortak plan | Pay |
|---|---|---|---|---|
| E × 1,11 | 32, 37 | 8 / 8 | 8 / 7 | 221 |
| E × 1,20 | 32, 37 | 8 / 7 | 7 / 7 | 198 |
| E × 1,20 | 32, 150 | 7 / 6 | 7 / 6, iki slotta birer CB kesilir | 37 |
| E × 1,24 | 32, 37 | 8 / 6 | 7 / 6 | 278 |
| `memcpy` yükü (5.3) | 4, 37 | 8 / 8, bir CB hiç çözülmez | 8 / 7 | 179 |
| `memcpy` yükü | 32, 37 | 7 / 5 | 6 / 5 | 233 |
| `memcpy` yükü | 4, 150 | 8 / 6 | 7 / 7 | 69 |
| `memcpy` yükü | 32, 150 | 6 / 5, iki CB hiç çözülmez | 5 / 5 | 9 |

  75 µs'lik plan payının (kural 4) bedeli, sınırdaki yüklerde bir yinelemedir: E × 1,11'de 8 / 8 yerine 8 / 7, E × 1,24'te 7 / 7 yerine 7 / 6. 20 MHz'te bütün satırlar 8 / 8'dir, en küçük pay 258 µs.
- **Tarama** (hesap): dört iletim türünün iki slottaki 16 bileşimi; slot başına d = 0, 50, 100, 150 µs; n = 4 ve 32; uyanma 37 ve 150 µs (plan 37 sayar); E çekirdeklerinde × 1,00–2,1 yavaşlama; 20 ve 40 MHz. İlk iletimin sınırı hepsinde 8'dir. **4 yinelemeden az alan** CB'si olan TB sayısı:

| Durum | Eski kural | Ortak plan ve kural 5 | En küçük pay, k*'a |
|---|---|---|---|
| Hız biliniyor, 10 240 durum | 362 | **0** (plan payı 60, 65 ve 70 µs iken 2, 0 iken 23) | 1 µs |
| Yavaşlama yeni başladı, 8192 durum: slot 8 eski hızla planlanır | 778 | 192; bir slotta en çok 6 CB | 0 µs |
| Gerçek hız bilinenden %10 yavaş, 10 240 durum | — | 155; bir slotta en çok 3 CB | 0 µs |
| Gerçek hız bilinenden %20 yavaş, 10 240 durum | — | 689; bir slotta en çok 4 CB | 0 µs |

  Plan payı 60–70 µs iken kalan 2 TB: 40 MHz, `memcpy` yükü, slot 8'de 3., slot 9'da 4. iletim, n = 32, her uyanma 150 µs (plan 37 sayar). Slot 9'un birer CB'si hiç başlamaz; 75 µs'de başlar.

- **Karar tiki k*:** uyanmalar 37 µs iken hiç aşılmaz; yavaşlamanın çözmenin rastgele bir anında başladığı 40 000 durumda en küçük pay 89 µs'dir. **Her uyanma 150 µs iken** aynı taramada 87 kez, en çok 34 µs aşılır: yavaşlama son yinelemede başlarsa çözme t_son'u en çok 35 µs aşar ve 180 µs'lik pay uyanma ve bildirimle tükenir. Hızın bilindiği, slot başına 1–8 TB'li 20 000 rastgele durumda aşılmadı (en küçük pay 4 µs). Aşımda sonuç atılmaz: `CrcEntry` geldiği tikte kullanılır, süreç o ana kadar meşguldür, yeniden iletim gerekiyorsa sonraki periyoda (u + 20) kalır (6.4 "Kaçırma davranışı").
- İki slotun çözmesi üst üste biner: slot 9'un CB'leri geldiğinde slot 8'inkiler sürer. C ≤ 14 ve satır ≤ 46 olduğundan hiçbir tek TB 4. iletimden ağır değildir.
- **Satır kümesinin etkisi** (hesap; MCS 27, tüm PRB'ler, iki UL slotunda aynı iletim; en küçük pay, µs; "eski" = en yüksek dolu sütuna kadar tüm satırlar):

| Bant | İletim | Satır / kenar, eski → küme | Olağan, 37 µs | Ağır, 37 µs | Ağır, 150 µs |
|---|---|---|---|---|---|
| 20 MHz | 1. (RV 0) | 4 / 76, aynı | 1482 | 842 | 616 |
| 20 MHz | 2. (+ RV 2) | 35 / 265 → 26 / 197 | 1308 → **1375** | 787 → **831** | 484 → **598** |
| 20 MHz | 3. (+ RV 3) | 46 / 316 → 36 / 243 | 1178 → **1331** | 740 → **803** | 401 → **520** |
| 20 MHz | 4. (+ RV 1) | 46 / 316 → 45 / 311 | 1178, aynı | 740 → 748 | 401 → 409 |
| 40 MHz | 1. (RV 0) | 4 / 76, aynı | 1091 | 738 | 512 |
| 40 MHz | 2. (+ RV 2) | 36 / 270 → 27 / 202 | 778 → **926** | 440 → **638** | 159 → **340** |
| 40 MHz | 3. (+ RV 3) | 46 / 316 → 37 / 248 | 591 → **847** | 287 → **514** | 6 (3 CB kesilir) → **222** |
| 40 MHz | 4. (+ RV 1) | 46 / 316, aynı | 591 | 287 | 6 (3 CB kesilir) |

  - Yukarıdaki süre tablosu değişmez: 4 ve 46 satırlık satırları kümeyle de aynıdır. En kötü durum 4. iletimdir.
  - Çözmesi en ağır ilk iletim MCS 27 değil MCS 20'dir: 13 satır, 144 kenar; 40 MHz'te 10, 20 MHz'te 5 CB. Pay 40 MHz'te 1101 / 772 / 464, 20 MHz'te 1444 / 886 / 616 µs'dir (aynı üç sütun). Z_c ≥ 208 olan tüm MCS'lerde ilk iletimin sınırı 8 yinelemede kalır.
- **Gereken çözücü hızı** (hesap): ağır yükte, 37 µs uyanmayla, plan 8 / 8'i çözücü taslaktan 40 MHz'te 1,08, 20 MHz'te 1,86 kat yavaş olana kadar korur; daha yavaşında sınır iner.
- 1P+2E yetmez: 40 MHz ağır yükte 8 yinelemeyle slot 9 2272 µs'de biter (sınırı 422 µs aşar); olağan yükte 1830 µs'de, yalnız 20 µs payla. CPU 10 ve 11 bu yüzden gerekir.
- Kapasite: iki slotta da 46 satır ve 8 yinelemeyle slot başına ağır yükte (37 µs) 20 MHz'te 15, 40 MHz'te 14 CB; olağan yükte 19 / 18. Üstünde kural 4 sınırı indirir.

**Kurallar (karar):**
1. **İşçi düzeni 1P+4E:** `l1-worker` CPU 0, 6, 7, 10 ve 11'dedir (F60). CPU 10 ve 11 de yalıtılır ve derin uykuları kapatılır; işletim sistemi ve çekirdek ağ CPU 8–9'dadır. İşçi başına doluluk, yoklama dahil, ≤ %29'dur; × 1,11'de ≤ %32 (hesap).
   - **CPU 2'ye CB verilmez.** Başlamış CB başka işçiye taşınamaz ve CPU 2'de `ran-slot` ile `l1-dl` onu her tikte keser: tik 50 µs erken gelir ve sonraki tiklerde MAC 300 µs sürerse 40 MHz'te bir slotun çözmesi 2855 µs'ye uzar (hesap).
   - CPU 2'nin boşluğundan yararlanmak da kazanç getirmez. Tik k + 1 en erken T(k + 1)'dedir; tik k'nin işi 40 MHz'te T(k) + 450 µs'ye kadar sürer (150 + 100 + 200). Güvenli boşluk 50 µs'dir ve yalnızca 4 satırlık CB (37 µs) sığar. CB'yi yalnızca bu boşluğa koyan düzen 4. iletimde aynı payları verir (hesap).
   - CPU 0 ve 6'da kesinti sınırlıdır ve hesaba katılmıştır: slot 9'un ön ucu (≤ 460 µs, bir kez) ve OFDM + PRACH.
2. **Dağıtım:** işçi başına ayrı kuyruk, ölçülen hızla en erken bitirene atama (aşağıda). Plan, slotun ilk TB'si gönderilmeden kurulur (kural 4); kabul edilen TB'ler `UlTtiRequest.pusch` sırasıyla, ters RM'si biter bitmez gönderilir. Liste sırası L2'nin öncelik sırasıdır.
3. **Yineleme:** üst sınır her TB'de `ldpc_max_iterations` = 8; CB CRC'si tutunca durur. Bir slotun bütün TB'leri aynı sınırla çözülür.
4. **Aşırı yük, ortak plan:** t_son = T(`pusch_due`) − 180 µs (hesap: 30 bildirim + 150 uyanma); `LdpcJob.deadline_ns` budur (4.1). `l1-ul` her UL slotunda, PUSCH kestirimi ve UCI bitince (3.3, adım 10), `plan_ul`'u (4.1) o slot ve sonraki UL slotu için birlikte çağırır; planın sınırı t_son − 75 µs'dir. Kabul edilen TB'lerin sınırı plandan gelir, kabul edilmeyen TB yalnızca birleştirilir ve `deadline_hit` ile bildirilir. Son sınırı 8'in altında kalan her TB'de `ldpc_iter_capped` artar. 7 ve 6 yinelemenin bedeli 5.3'tedir: 37 ve 46 satırda ölçülen noktalarda 0; 28 satırda 1,5 dB'de BLER 0 → 0 / 0,040, 1,0 dB'de 0,405 → 0,848 / 0,995. Olağan işleyişte sınır 8 kaldığından bu bedel ödenmez.
   - **75 µs plan payı** (karar) takvime yazılmayan üç şeyi karşılar: planın kendi süresi (yük sığarken ≤ 1,3 µs, en çok 45 µs; ilk TB'nin gönderilmesini geciktirir), önceki slotun TB CRC ve bildirimi (30 µs; CPU 0'daki işçiyi keser) ve çalmanın tahminden sapması. Üçünün toplamı 75 µs'yi aşabilir, ama ilk ikisi beş işçiden yalnız birini geciktirir. Değer taramayla seçildi (hesap, RM_i ile; hızın bilindiği 10 240 durum): 60, 65 ve 70 µs'de 2 TB'nin birer CB'si hiç başlamaz, 75 µs'de her CB en az 4 yineleme alır. 60 µs'ye göre bedeli, ortalama yineleme sınırının 7,955'ten 7,950'ye inmesidir; hız %10 yanlış bilinirken 4 yinelemenin altında kalan TB 207'den 155'e iner.
5. **Süre sınırı çözmenin bitişini kapsar.** Kararı, CB'yi alan işçide çalışan görev verir; havuz CB durumu yazmaz:
   - *Başlatma:* CB, güncel `iteration_limit` ile t_son'a yetişiyorsa başlar. Yetişmiyorsa ama 4 yinelemeyle yetişiyorsa yine başlar. 4 yinelemeyle de yetişmiyorsa görev onu `NotDecoded` yazar ve tamamlar. İşçi bu CB'yi almadan önce, onu yetiştirebilecek başka işçiye bırakır (işçi döngüsü, adım 1).
   - *Süren CB:* bir sonraki yineleme t_son'dan sonra bitecekse CB yineleme sınırında bırakılır, CRC'si tutmamışsa `NotDecoded` olur. Sonraki yinelemenin süresi iki değerin büyüğüdür: modeldeki yineleme süresi · r_i ([çevrim(8) − çevrim(4)]/4) ve bu CB'nin şimdiye kadarki en kısa yinelemesi (ilki hariç; ikinci yinelemeden önce tek ölçüm odur). En kısası alınır, çünkü kesinti yalnız denk geldiği yinelemeyi uzatır.
   - **Bu kural CB'nin denenmesini garanti etmez.** Hız biliniyorsa taranan her durumda her CB en az 4 yineleme alır. Yavaşlama yeni başlamışken veya gerçek hız bilinenden yavaşken bazı CB'ler başlamadan kalır (yukarıdaki tablo).
   - *MAC'in gördüğü:* `NotDecoded` CB'si olan TB, `CrcEntry{Present, tb_ok = false, deadline_hit = true}` ile bildirilir (4.1); k* için yukarıdaki sınır geçerlidir. L2 olağan HARQ yeniden iletimini verir: aynı NDI, sıradaki RV, `new_data = false`. Yumuşak tampon ve çözülmüş CB'ler korunduğundan sonraki iletim yalnız eksik CB'leri çözer; yük o iletimde küçülür.
6. **Çözücü:** 5.3 çevrimleri üretim çözücüsü için üst sınırdır. Yol: sıkıştırılmamış kontrol mesajı (4.1, "Kontrol düğümü"), satır derecesine göre açılmış döngü, yineleme başına CRC ile erken durdurma.

**Atama algoritması ve kuyruk arayüzü** (`WorkerPool`; yeri `src/common`, `platform.md` 4.3). İş gönderen tek thread `l1-ul`'dur.

Gönderimde her CB için, sırayla:
1. Her işçi i için başlangıç s_i = max(son_i, şimdi + w_i). son_i, sıradaki işlerin tahmini bitişidir; işçi boşsa şimdidir. İşçi uyanıksa veya gönderenle aynı CPU'daysa w_i = 0, uyuyorsa 37 µs.
2. Bitiş b_i: s_i'den başlayıp çevrim_i · r_i / frekans_i kadar iş, takvimdeki kesintilerde durarak. çevrim_i, açılışta ölçülen maliyet modelinin değeri; r_i, işçinin ölçülen hız oranıdır (ikisi aşağıda).
3. CB, b_i'si en küçük işçinin kuyruğuna girer; eşitlikte küçük indeksli işçi. son_i = b_i, b_i kuyruk elemanına yazılır.

**Ortak planın CPU ölçütü: `LdpcDecoder::fits` → `WorkerPool::estimate`.** Plan, yukarıdaki atamayı işleri göndermeden yürütür:

| Konu | Kural |
|---|---|
| Girdi | Slot ve TB sırasıyla gruplar: {hazır anı, P ve E çevrimi, CB sayısı}. Bir TB'nin CB'leri aynı maliyettedir; çevrim, slotun denenen sınırıyla maliyet modelinden gelir |
| Başlangıç | İşçi i için son_i: önceki slotun kuyruktaki ve süren işleri böylece hesaba girer |
| Hazır anı, slot u | TB t: şimdi + Σ_{i ≤ t} RM_i. RM_i = [500 + 0,45·G_i + (`new_data` ? 0,2·C_i·N_cb,i : 0)] çevrim / 2,1 GHz (G_i: TB'nin LLR sayısı; son terim yumuşak tamponun sıfırlanması). Ölçülen 20 noktanın üst sınırıdır (`phy_rate_match_bench` düzeni, tampon L3'ün dışında); tam bant 40 MHz'te ilk iletim 60, yeniden iletim 27 µs. **İlk TB'nin hazır anı da kendi ters RM'sinden sonradır.** Plan süresi eklenmez, plan payındadır |
| 5 işçi, en erken bitene atama | Grubun her CB'si, takvim ve r_i ile b_i'si en küçük işçiye konur; yalnızca o işçinin b_i'si yeniden hesaplanır |
| Hazır anı, slot u + 1 | **En erken varışla, d = 0:** T(u + 2) + 10 + 37 + 10·n + 80 + Σ_{i ≤ t} RM_i (aynı formül; `new_data` u + 1'in isteğinden). Pay, gerekebilecek her durumda ayrılır. İşi olmayan işçide başlangıca 37 µs uyanma eklenir |
| Takvim | **En geç varışla, d = 150 µs** (aşağıda). İki d bilerek farklıdır: takvim de d = 0 ile kurulsaydı pencereler gerçek kesintiden önce biter, hızın bilindiği 10 240 durumun 135 TB'sinde CB 4 yinelemenin altında kalırdı (hesap). Kesintiler planın içinde sayılır; takvimde olmayanlar plan payındadır (kural 4) |
| Ölçüt | Her slotta son grubun bitişi ≤ t_son − 75 µs |
| İş çalma | Hesaba katılmaz: çalma koşulu (işçi döngüsü, adım 2) işi daha erken bitirecekse veya sahibi gecikmişse taşır. Gerçek bitişi az sayıda durumda geciktirir; plan payı ve kural 5 bunun içindir |
| Ölçülen hız | r_i planda ve atamada aynıdır. Yavaşlama en az iki yineleme yapan ilk CB'de öğrenilir: süren slot eski hızla planlanmıştır, sonraki slotun planı yenisiyle kurulur. Süren slotun sınırı düşürülmez, kural 5 sınırlar |
| Yükseltme | Önceki slotun son `on_done`'ı veya `lost_samples` > 0 gelince, arka uçta tek slot kaldıysa `raise_ul`: kalan CB'ler (`cbs_left`) hiç başlamamış, bütün işçiler boş sayılır (`from_idle`); sınır artarsa `iteration_limit` yazılır. Bu kestirim **kesin üst sınır değildir**: iş fazla, dağılım iyimser sayılır, çünkü kuyruktaki CB'ler yeniden dağıtılmaz. Yavaş işçinin kuyruğunda kalan CB'yi adım 1'in ilk bakışı ve çalma P işçisine taşır; yine de sığmayan kural 5'e düşer |
| Yükseltmeden sonra kuyruk | Yayımlanmış iş değişmez: çevrimleri ve b, gönderimdeki sınırındır. Bundan sonra yalnız çalma kararında kullanılırlar; görev gerçek sınırı `iteration_limit`'ten okur. Yükseltilen slot havuzda tek olduğundan sonraki planın son_i'si etkilenmez (sonraki UL slotu en erken 2,5 ms sonradır) |

**Hesap maliyeti** (ölçüm, CPU 0, 2,1 GHz; ortanca; CPU 6'nın takviminde 19 pencere): sığma denetimi başına slotta 1 TB / 14 CB ile 0,5 µs, 8 TB / 16 CB ile 1,3 µs, 8 TB / 128 CB ile 4,3 µs (`g++ -O2 cost.cpp`; taslak depoda değildir).
- Yük sığarken tek denetim yapılır: ≤ 1,3 µs. Taranan aşırı yüklerde iki slotun planı birlikte en çok 14 denetimdir (7 µs). Üst sınır 34 denetim (4.1), varsayılan `ul_max_cb_per_slot` = 14 ile 45 µs'dir (hesap: 34 · 1,3); buna yalnızca TB düşürülürken yaklaşılır.
- **Taşma:** `kMaxPlanTb`, `kMaxPusch`'a eşittir ve grup sayısı ≤ 16'dır; taşma olmaz. Plan kabul ettiği halde `submit` yer bulamazsa TB `false` yoluyla kapanır (aşağıda, derinlik 128).

**Sonraki slotun isteği `l1-ul`'a nasıl ulaşır.** `l1-rx`, slot u'nun işini yazarken T(u + 1) geçmiştir. u + 1 UL slotuysa onun geç istek denetimini (6.4) o anda yapar ve isteğin kopyasını `UlSlotJob.next`'e koyar (6.1).

| Durum | Plan |
|---|---|
| İstek elde | İki slot birlikte planlanır. PDU'lar ve HARQ kayıtları yükü verir: süreçler slot u'nunkilerden ayrı olduğundan kayıtlar kesindir |
| İstek geç geldi veya hiç gelmedi | `has_next = false`: u + 1 `LateRequest`'tir, alınmaz. Pay ayrılmaz, u tek başına planlanır. Sonradan gelen istek `Late` olarak kapanır ve planı değiştirmez |
| İstek elde, u + 1'in örnekleri kayıp | u + 1'in işi `NotProcessed` ile kapanır; süren slot u için `raise_ul` |
| PUSCH DTX | u'nunkiler plandan önce bilinir ve girmez. u + 1'inkiler ayrılan payı kendi planında geri verir |

Örnekler (hesap, 40 MHz, iki slotta 4. iletim, n = 32, uyanma 37 µs): `memcpy` yükünde plan 6 / 5'tir; u + 1'in isteği yoksa slot 8 8 yineleme alır; slot 8'in CB'leri 3. yinelemede tutarsa slot 9'un sınırı sürerken 5'ten 7'ye çıkar. E × 1,20'de plan 7 / 7'dir; u + 1'in örnekleri kaybolursa ön ucunun penceresi takvimden silinir ve slot 8'in sınırı sürerken 7'den 8'e çıkar (pencere kalsaydı 7'de kalırdı).

**Maliyet modeli çevrim_i** (açılış ölçümü). Sabit tablo koda yazılmaz. Girdi satır sayısı değil **etkin satır kümesidir**: maliyet, kümedeki satır sayısı n ve kenar sayısı E ile doğrusaldır. İkisi birlikte satır derecesini kapsar: derecesi d olan satırın yineleme başına maliyeti q + r·d'dir.

```cpp
// src/phy/ldpc/cpu/cost_model.h
struct LdpcCostModel {                 // çekirdek sınıfı (P, E) başına bir tane
  struct Fit  { float core, per_row, per_edge; };           // çevrim; core: yalnız satır 0–3
  struct Cost { Fit it4, it8; };                            // 4 ve 8 yineleme
  std::array<std::array<Cost, 51>, 2> cost;                 // [BG − 1][Z_c'nin 51 değer içindeki sırası]
  [[nodiscard]] uint32_t cycles(uint8_t base_graph, uint8_t z_index, uint64_t active_rows, uint8_t iterations) const noexcept;
};
```

- **Formül:** (n, E) = `count_rows(active_rows)`; E_K: çekirdeğin kenar sayısı (BG1 76, BG2 36). c_t = `core` + `per_row`·(n − 4) + `per_edge`·(E − E_K), t = 4 ve 8 yineleme için ayrı. çevrim = c₄ + (yineleme − 4)/4 · (c₈ − c₄).
- **Ölçüm noktaları:** BG ve Z_c başına 3 küme · 2 yineleme (4 ve 8) = 6. Kümeler: K çekirdek; H çekirdek + en yüksek dereceli (4…R − 1) satırların üçte biri; A tüm satırlar. `core`, `per_row`, `per_edge` bu üç kümeden tam çözülür. H'nin satır başına kenarı A'nınkinden yüksek olduğundan satır ve kenar maliyeti ayrılabilir.
- **Ölçüm:** `open` içinde, işçi thread'leri kendi CPU'larında ve önceliklerindeyken. 2 BG · 51 Z_c · 6 nokta; nokta başına 2 ısınma ve 16 tekrar, ortanca; erken durdurma kapalı, sabit tohumlu rastgele LLR. Tüm işçiler her noktayı aynı anda ölçer (bariyerle), böylece paylaşılan L2'nin etkisi değere girer. Sınıfın değeri, o sınıftaki işçilerin en büyüğüdür. Süre ≈ 0,31 s (hesap: E çekirdeği, 1,5 GHz, vektör sayısıyla orantılı).
- Süre `ticks()` ile ölçülür, sabit frekansla (`WorkerSpec.khz`) çevrime çevrilir.
- **Sapması** (5.3): satır + kenar modelinde en büyük hata Z_c ≥ 192'de P %1,7, E %4,1; Z_c = 96'da P %4,3, E %6,5. Ortalama her durumda ≤ %2,2. Yalnız kenar sayısıyla en büyük hata P'de %3,3, E'de %7,2 olurdu. Kalan fark r_i ile kapanır.
- BG1, Z_c = 384 köşelerinden biri 5.3 tablosunu %20'den çok aşarsa (`CpuLdpcDecoder::slowdown()` > 1,2) `CpuL1::open` `warn` yazar: 40 MHz ağır yük 8 yinelemeyle sığmaz ("gereken çözücü hızı", yukarıda).
- **NEON ve skaler çekirdekte yöntem, formül ve kod aynıdır;** yalnızca ölçülen köşeler değişir. Tek türlü makinede tek sınıf vardır. `CudaL1` aynı kümeyi kullanır, süre modeli kendisinindir (`orin-nx.md` 4.7).

**Ölçülen hız r_i** (gerçekleşen / modeldeki çevrim). İşçi her CB'nin sonunda x değerini bulur ve r_i ← max(1, x, r_i − (r_i − x)/16) yazar: yavaşlama en az iki yineleme yapan ilk CB'de, hızlanma yavaş yansır. Donanımda (E, yüklü makine) okunan / gerçek 0,93–1,07, ortanca 0,96–0,99; ± %2 yalnız yapay sürelerle sağlanır.
- x = ilk yineleme dışındaki en kısa yinelemenin süresi / modeldeki yineleme süresi ([çevrim(8) − çevrim(4)]/4). İlk yineleme sayılmaz: mesaj çıkarmaz, E'de %14'e kadar kısadır.
- İki yinelemede biten CB'de x, iki yinelemenin kısasıdır ve r_i'yi yükseltebilir: tek kesintiye dayanıklıdır; ilk yineleme kısa olduğundan yalnız eksik okur. Tek yinelemede biten CB r_i'yi yükseltmez.
- Üçten az yinelemede biten CB'nin bütün süresi / modeldeki çevrimi r_i'yi yalnız indirebilir: yüksek SNR'de her CB tek yinelemede bitse de geçmiş bir yavaşlama unutulur.
- En kısa yineleme alınır; kesinti yalnızca denk geldiği yinelemeyi uzattığından ölçümü bozmaz.
- Zaman damgası, kural 5'in yineleme sınırında zaten aldığı `ticks()`'tir; ek ölçüm yoktur.
- Kural her işçiye uygulanır; CPU 10 ve 11'de komşu yükünü, tüm işçilerde frekans düşüşünü yansıtır. `ldpc_cycle_ratio{cpu}` metriği bu değerdir (`platform.md` 4.3).

İşçi döngüsü:
1. *Sığma:* şimdi + en az çevrim · r / frekans ≤ işin süre sınırı (LDPC'de en az çevrim 4 yinelemeninki, süre sınırı t_son'dur).
   - **Önce diğer kuyrukların başlamamış ilk işine bakar.** İş sahibinde sığmıyorsa ve kendisinde sığıyorsa ya da hiçbir işçide sığmıyorsa alır; birden çoksa süre sınırı en yakın olanı. Bırakılan iş kuyruğun başındadır, 2. adım ise sona bakar: bu bakış olmasaydı iş arkasındakiler bitene kadar görünmez, gerçek hız bilinenden %20 yavaşken k* 68 durumda, en çok 152 µs aşılırdı (hesap, yukarıdaki 10 240 durum).
   - Sonra kendi kuyruğunun başındaki işe bakar. İş kendisinde sığıyorsa alır. Kendisinde sığmıyor ama başka bir işçide sığıyorsa kuyrukta bırakır ve 2. adıma geçer. Hiçbir işçide sığmıyorsa yine alır: her iş tam bir kez çalışır, `NotDecoded` kararını görev verir (kural 5).
2. Kuyruğu boşsa veya başındaki işi bıraktıysa, diğer kuyrukların her birinin son başlamamış işine bakar; koşulu sağlayanlar arasında b'si en büyük olanı alır. Koşul: iş kendisinde sığar ve
   - şimdi + kendi süresi < max(b, şimdi + sahibinin süresi); ya da
   - sahibi gecikmiştir (şimdi + sahibinin süresi ≥ b + 37 µs) ve kendi süresi ≤ 1,25 · sahibinin süresi.

   Süreler işin gönderimdeki çevrimleridir. **Tam sınırın t_son'a yetişmesi aranmaz:** 4 yinelemeyle sığan iş çalınabilir, gerisini kural 5 belirler.
3. Alacak iş yoksa ama havuzda başlamamış CB varsa (`pending` > 0) uyumaz; `cpu_relax()` ile 1. ve 2. adımı yineler. Sahibi 37 µs gecikirse iş, süresi sahibininkinin 1,25 katını aşmayan işçi için çalınabilir olur; kimsenin uyandırması gerekmez.
4. `pending` = 0 ise `platform.md` 2.4'teki bekleme biçimi: en çok 5 µs `cpu_relax()`, sonra futex.

**Uyandırma:** yalnızca `submit` uyandırır, uyuyan tüm işçileri tek çağrıyla. Uyuyan işçi varken başlamamış CB kalmış olamaz: uyku koşulu `pending` = 0'dır, onu yalnızca `submit` artırır ve b sonradan değişmez. Yoklama en geç t_son'da biter. Tablodaki süreler bu kuralla hesaplanmıştır.

Takvimi `l1-ul` her UL slotunda, plandan önce, en kötü bütçelerle ve gelmemiş slot için **en geç varışla (d = 150 µs)** yazar: CPU 0 → sonraki UL slotunun ön ucu, T(u + 2) + 150 + 47'den 10·n + 80 + Σ RM_i (u + 1) µs boyunca (n ve RM_i isteğinden; slot yoksa pencere yok); CPU 6 → u + 1'in UL sembolü başına, sembolün sonu + 150'den 10 µs OFDM ve T(u + 2) + 150 + 47'den 150 µs PRACH; CPU 7, 10, 11 → boş. Örnekleri gelmiş slotun penceresi gerçek varışla yazılır. 20 MHz'te 80, 10 ve 150 µs yarıya iner. Bütçe tutmazsa farkı işçi döngüsünün 2. ve 3. adımındaki çalma kapatır.

```cpp
enum class CoreClass : uint8_t { P, E };
struct WorkerSpec {                    // configs/host'tan; tek türlü makinede hepsi aynı sınıf
  uint8_t cpu; CoreClass core; uint32_t khz;   // sabitlenmiş frekans (platform.md 2.2)
};
struct BusyWindow { uint64_t begin_ns, end_ns; };          // daha yüksek öncelikli iş; CLOCK_MONOTONIC
struct PoolTask {                      // yayımlandıktan sonra değişmez
  Task fn;                             // fn(işçi numarası); Task: platform.md 4.3
  uint32_t cycles_p, cycles_e;         // işin tamamı: atama ve çalma
  uint32_t min_cycles_p, min_cycles_e; // yarıda bırakılabilen işin en azı: sığma (işçi döngüsü, adım 1)
  uint64_t deadline_ns;                // süre sınırı; sınırsız işte UINT64_MAX
};
struct PoolGroup  { uint64_t ready_ns; uint32_t cycles_p, cycles_e; uint16_t count; };   // aynı maliyetli, gönderilmemiş işler

class WorkerPool final : public Executor {
 public:
  static constexpr size_t kMaxWorkers = 8, kQueueDepth = 128, kMaxWindows = 32;
  // Yalnızca gönderen thread:
  void set_calendar(size_t worker, std::span<const BusyWindow>) noexcept;     // artan sırada, ≤ kMaxWindows
  // Atama yapmadan: gruplar sırayla atansa her birinin son bitişi, ns. from_idle: kuyruklar ve süren işler yok sayılır
  void estimate(std::span<const PoolGroup>, std::span<uint64_t> finish_ns, bool from_idle) const noexcept;
  [[nodiscard]] bool submit(std::span<const PoolTask>) noexcept;              // hepsi ya da hiçbiri
  [[nodiscard]] bool execute(Task, uint32_t producer) noexcept override;      // çevrim 0: en erken boşalan işçi
  // Yalnızca o işçinin kendisi:
  void report_ratio(size_t worker, uint32_t ratio_q16) noexcept;              // r_i
  // Her thread:
  [[nodiscard]] uint64_t steals(size_t worker) const noexcept;                // başka kuyruklardan aldığı iş (pool_steals)
};
struct QueueCell {                     // iç yapı; n. iş, halkanın n mod 128. elemanındadır (n: bilet)
  std::atomic<uint64_t> state;         // 4n boş, 4n + 1 hazır, 4n + 2 alındı
  std::atomic<uint64_t> finish_ns;     // b
  std::atomic<uint64_t> cycles, min_cycles, deadline_ns;   // PoolTask'taki değerler (P | E << 32); işçi CAS'tan önce okur
  Task fn;                             // yalnız işi alan okur
};
```

**Kuyruk protokolü.** Tek üretici `l1-ul`'dur. Sahip baştan ilerler, diğerleri ilk ve son başlamamış işe bakar; işi, `state`'i CAS ile değiştiren alır. Kilit yoktur, bir iş tam bir kez çalışır.

| Adım | Kim | İşlem | Bellek sırası |
|---|---|---|---|
| 1. Yer denetimi | `l1-ul` | Yazılacak tüm elemanlarda `state` = 4n mi? Biri değilse hiçbiri yayımlanmaz, `submit` `false` döner | `acquire` (adım 5 ile eşleşir) |
| 2. Yayımlama | `l1-ul` | `pending` += k; `fn`, `finish_ns`, `cycles`, `min_cycles` ve `deadline_ns` yazılır; `state` ← 4n + 1; kuyruk sonu ← n + 1 | `pending` ve atomik kopyalar `relaxed`; `state`, kuyruk sonu `release` |
| 3. Uyandırma | `l1-ul` | Tüm elemanlardan sonra bekleme sayacı + 1, uyuyan varsa futex | `release`; işçi sayacı kuyruklara bakmadan önce `acquire` ile okur |
| 4. Sahiplenme | Sahip veya çalan | `state` = 4n + 1 olan elemanın atomik kopyaları okunur ve koşula bakılır; işçi kendini meşgul yazar; CAS 4n + 1 → 4n + 2. Başarılıysa hemen `pending` −= 1. Başarısızsa eleman başkasınındır: çalan için bu bakış boş döner ve döngü yinelenir, sahip sıradaki elemana geçer | `state` okuma `acquire`, atomik kopyalar `relaxed`; CAS başarı `acquire`, başarısızlık `relaxed`; `pending` `relaxed` |
| 5. Boşaltma | İşi alan | `fn` yerel kopyaya alınır, **iş çalıştırılmadan önce** `state` ← 4(n + 128) | `release` |

- Atomik kopyalar yayımlandıktan sonra değişmez; bırakılan iş (adım 1) kuyrukta aynı biletle kalır. Çalan onu okurken eleman başkasına geçip yeniden doldurulursa bilet değişmiştir ve CAS başarısız olur; eski b ile iş alınamaz.
- Başı yalnız sahip yazar ve çalınmış elemanları atlar; çalanlar ipucu olarak okur.
- "İşçi boş" bilgisini (atama, adım 1) işçi, iş bulamadığı bakışın sonunda kuyruk başıyla birlikte yazar ve CAS'tan önce geri alır. `l1-ul` onu, o biletten sonraki elemanların hepsi boşaltılmışsa (`acquire`) ve sonra yeniden okuduğunda değişmemişse kabul eder: CAS'ın hemen ardından kesilen işçi boş sayılmaz.
- **Kapanış.** Çözücü yok edilmeden kabul ettiği her işin `on_done`'ı çalışmış olmalıdır. Havuzun yıkıcısı önce durdurma bayrağını yazar, sonra bekleme sayacını artırır. İşçi her turda sırayla sayacı, bayrağı ve kuyrukları okur; bayrağı gördüğü turda iş bulamazsa ve `pending` = 0 ise çıkar. Böylece gönderilmiş her iş çalışır ve hiçbir işçi uykuda kalmaz. Havuz, işlerinin yazdığı `SerialExecutor` ve `Notifier`'dan önce kapatılır: son işin tamamlanması tüketildiğinde işçi hâlâ `execute` içinde olabilir.
- Taslağı, bırakma kuralı ve atomik kopyalarla birlikte, 5 işçi ve rastgele dağıtılmış 600 000 işle denendi: her iş tam bir kez çalıştı, ThreadSanitizer uyarı vermedi (`g++ -std=c++20 -fsanitize=thread`, `setarch -R`). `cbs_left` `complete_one`'dan sonra eksiltilince aynı denemede 6 kez, geri verilip yeniden kullanılan işin sayacına yazıldı.
- Derinlik 128: en kötü durumda bir UL slotunda `kMaxPusch` 8 · `kMaxCb` 16 = 128 CB. `submit` yer bulamazsa `false` döner; TB çözülmeden `deadline_hit = true` ile bildirilir.

**Tamamlanma yolu: işçiler → `l1-ul`.** `l1-ul`'un yürütücüsü `SerialExecutor`'dır (`platform.md` 4.3): işçi başına bir SPSC halka (`SpscRing<Task, 64>`), çok üreticili kuyruk yoktur.

1. Havuz işi `fn(worker)` ile çağırır; işçi numarası göreve parametre olarak geçer.
2. İş bitince görev önce CB'nin sonucunu yazar ve `cbs_left`'i eksiltir, **sonra** `JoinCounter::complete_one(worker)` çağırır ve işe bir daha dokunmaz (4.1, kural 2); sayacı sıfırlayan işçi `on_done`'ı `execute(on_done, worker)` ile **kendi halkasına** yazar ve `l1-ul`'un `Notifier`'ını uyandırır.
3. `l1-ul` her uyanışta önce `ul_job`'u, sonra `run_pending()` ile tüm işçi halkalarını sırayla boşaltır. Ön ucun ortasında yoklamaz: UCI'nin sınırı daha yakındır. Bir bakışta bulunan bitişler `pusch_due`'su erken olandan başlayarak bildirilir; sonraki slotun TB'si öndekini bekletmez.

- **`execute` hiçbir zaman `false` dönmez.** Aynı anda en çok `kMaxLdpcJobs` = 32 iş vardır (hesap: 2 UL slotu · `kMaxPusch` 8 = 16 süren + 16 ayrılmış kayıt, 6.1); hepsinin son CB'si aynı işçide bitse bile 64'lük halkaya sığar. `false` tasarım hatasıdır (`fatal`).
- İşler arasında sıra yoktur; `on_done` işini kendisi taşır.

Kabul ölçümü `/tests/bench` içindeki kayıtlı kıyaslamalarla, sabitlenmiş frekansta yapılır; gerileme sınırı %5 (hedef).

---

## 6. L1–L2 arayüzü

Yapı [FAPI-M] ve [FAPI-S]'de açıklanan SCF 222 mesaj modelini izler; ikili uyumluluk hedeflenmez. Arayüz `/src/phy/api` içindedir; ran-protocols.md yalnızca bu başlıklara bağlanır.

Bu bölüm iki L1 arka ucu için de geçerlidir: `CpuL1` ve `CudaL1` (6.5). `l1-dl`, `l1-rx` ve `l1-ul`, `CpuL1`'in thread'leridir; `CudaL1`'de aynı halka uçlarını tutan thread'ler `orin-nx.md`'dedir. "L1 içi" halkalar `CpuL1`'e aittir.

### 6.1 Taşıma kuralları

- Süreç içi, C++20 `struct`. Çalışma anında bellek ayrılmaz. Bu bölüm arayüzün tek tanımıdır.
- Mesajlar etiketli, sabit boyutlu ve `trivially copyable`'dır; PDU listeleri `StaticVector`'dür. DCI ve UCI bitleri mesajın içinde, TB tampon başvurusuyla taşınır.
- Sayısal alanlar SI veya 3GPP indeksidir; kesirli alanlar `float`.

Halkalar (`SpscRing`, her birinin tek üreticisi ve tek tüketicisi vardır):

| Halka | Üretici → tüketici | Eleman | Derinlik |
|---|---|---|---|
| `phy_ctl` | `ran-slot` → `l1-dl` | `PhyControlRequest` | 4 |
| `phy_dl` | `ran-slot` → `l1-dl` | `DlSlotRequest` | 8 |
| `phy_ul` | `ran-slot` → `l1-rx` | `UlTtiRequest` | 8 |
| `ind_slot` | `radio-rx` → `ran-slot` | `PhyIndication`: Slot | 8 |
| `ind_rx` | `l1-rx` → `ran-slot` | `PhyIndication`: Rach, Error | 64 |
| `ind_ul` | `l1-ul` → `ran-slot` | `PhyIndication`: Crc, RxData, Uci, Error | 512 |
| `ind_dl` | `l1-dl` → `ran-slot` | `PhyIndication`: Control, Error | 64 |
| `ind_tx` | `radio-tx` → `ran-slot` | `PhyIndication`: Error (`SlotMissed`, 6.4) | 16 |
| `l1_ctl` (L1 içi) | `l1-dl` → `l1-rx` | `L1Control`: Config, Start, Stop (6.4), Step (6.5) | 4 |
| `ul_job` (L1 içi) | `l1-rx` → `l1-ul` | `UlSlotJob` (aşağıda) | 8 |
| `grid_free` (L1 içi) | `l1-ul` → `l1-rx` | Boşalan ızgaranın numarası, `uint8_t` | 8 |
| `l1_ack` (L1 içi) | `l1-ul` → `l1-dl` | Biten kontrol işlemi, `L1Control::Type` | 4 |
| `l1_step` (L1 içi) | `L1::step`'i çağıran → `l1-dl` | `dl_due`, `SlotPoint`; yalnız adımlı kip (6.5) | 1 |

- DL, UL DCI ve TB başvuruları tek `DlSlotRequest` elemanıyla yazılır; L1 yarım slot görmez.
- **`UlTtiRequest`'in yolu:** `l1-rx` PRACH'i işler ve isteğin tamamını, `harq_release` dahil, `ul_job` ile slot sırasıyla `l1-ul`'a geçirir. `l1-ul` her işte önce `harq_release`'i, sonra PUCCH'i, sonra PUSCH'u işler (5.4).
- **Slot tikini yalnızca `radio-rx` üretir:** slot n − 1'in son örneğini alınca `Slot` elemanını `ind_slot`'a yazar (`platform.md` 2.6). `radio-rx`'in gövdesi ve tik üretimi `src/gnb`'dedir; L1, tikin kaynağını bilmez. `l1-rx` seçilmedi: o anda son sembolün FFT'si veya PRACH ile (≤ 150 µs) meşgul olabilir ve gecikme doğrudan DL payından düşer. Tik örnek sayacından türetilir; kayıp örnekte de gelir.
- LDPC arka ucu halkaya yazmaz; sonuç tamamlanma işiyle `l1-ul`'a döner (4.1).
- Aynı PUSCH'ta `RxData`, `Crc`'den hemen sonra gelir ve aynı `handle`'ı taşır. Bir UL PDU'sunun `Error`'ı (`InvalidPdu`, `PoolExhausted`) o PDU'nun kapanış elemanından **önce** yazılır: PUSCH'ta `Crc`'den, PUCCH'te `Uci`'den. Sonra yazılsaydı `Crc`'yi alıp halkayı boş gören L2 `PoolExhausted`'ı kaçırır, sonucu OLLA'ya yanlış yazardı.
- `ran-slot`'u iki olay uyandırır: `ind_slot`'a yazılan tik ve `ind_dl`'ye yazılan `Control` (Start öncesi ve Stop sonrası tik yoktur). Hücre dururken L2'nin kendi komut halkasına (`l2_cmd`) yazılması da uyandırır (`ran-protocols.md` 10.2). Diğer bildirimler uyandırmaz; tik işlenmeden önce sırayla `ind_ul`, `ind_dl`, `ind_tx` ve `ind_rx` boşaltılır.
- `l1-rx`'i UL örnek bildirimi, `l1_ctl` ve **`phy_ul`'a yazılan her istek** uyandırır (geç istek denetimi, 6.4). `l1-dl`'yi `phy_ctl`, `phy_dl`, `l1_ack` ve kendi zamanlayıcısı uyandırır (6.4).

**`UlSlotJob` ve UL ızgaraları** (`CpuL1` içi, `src/phy/processor/queues.h`):

```cpp
struct CellContext;                    // Config'te kurulan değişmez tablolar
inline constexpr uint8_t kUlGrids = 4, kNoGrid = 0xFF;
struct UlSlotJob {
  enum class Type : uint8_t { Slot, Late, Config, Start, Stop, Step } type;
  uint8_t  grid;                       // 0 … kUlGrids − 1; yalnız Slot, diğerlerinde kNoGrid
  uint32_t lost_samples;               // slottaki eksik örnek; > 0 ise her PDU NotProcessed
  bool     has_next;                   // yalnız Slot: slot + 1 UL slotudur ve isteği geldi
  const CellContext* context;          // yalnız Config
  UlTtiRequest request;                // Slot ve Late; kopyası taşınır
  UlTtiRequest next;                   // has_next ise slot + 1'in isteği: yalnız ortak yineleme planı için (5.4), işlenmez
};
struct L1Control {                     // l1_ctl
  enum class Type : uint8_t { Config, Start, Stop, Step } type;
  const CellContext* context;          // yalnız Config
};
```

- Izgara: `max_n_rx` · 14 · 12·`max_carrier_n_rb` adet `cf32`, 64 bayt hizalı; `open`'da ayrılır (40 MHz, 1 RX: 142 464 bayt; hesap). `open` dört numarayı `grid_free`'ye yazar.
- **Sahiplik:** `l1-rx` numarayı slotun ilk UL sembolünde alır, ızgarayı yazar, `ul_job` ile devreder. `l1-ul` ızgarayı UCI çözmesi bitince (3.3, adım 10; ters RM'den önce) `grid_free`'ye geri yazar. `l1-rx`'i uyandırmaz.
- **Sayı** (hesap): slot u'nun başında en çok 3 ızgara doludur: u (yazılıyor), u − 1 ve u − 2. Sonuncusunun ön ucu 150 µs uyanma ve n = 32 ile en geç T(u) + 210 µs'de biter (150 + 560 − 500). Dördüncüsü yedektir.
- `grid_free` boşsa slot alınmaz: isteği `Late` olarak geçirilir, `ul_grid_empty` artar. PRACH ızgara kullanmaz ve işlenir.

**Dolu halka.** `try_push` `false` dönerse mesaj gönderilmemiştir ve içindeki her `BufferRef`'in hakkı **üreticide kalır**; üretici onu `adopt()` edip bırakır:

| Halka | Hakkı bırakan | Sonuç |
|---|---|---|
| `phy_dl` | `ran-slot` | Tasarım hatası (`fatal`): L2 slot başına bir eleman yazar, L1 slot başına bir eleman alır |
| `phy_ul`, `phy_ctl`, `ind_slot`, L1 içi kontrol | `BufferRef` taşımaz | Tasarım hatası (`fatal`) |
| `ul_job` | `BufferRef` taşımaz | `l1-rx` yer açılana kadar bekler. En çok 4 eleman `Slot`'tur (ızgara sayısı); `l1-ul`, `Slot` dışındaki her elemandan sonra `l1-rx`'i uyandırır. Stop'ta veya toplu geç istekte 8'den çok `Late` olabilir. |
| `ind_ul` | `l1-ul` | Tasarım hatası (`fatal`): derinlik en kötü durumu kapsar. `Crc` ile `RxData` çifti, ikisine de yer varsa yazılır |
| `ind_rx` | `BufferRef` taşımaz | Eleman düşer, sayaç artar; `Rach` düşerse UE öndiziyi yeniden gönderir |
| `ind_dl` | `BufferRef` taşımaz | Son boş yer `Control` içindir; `Error` düşer, sayaç artar. `Control` sığmazsa tasarım hatası (`fatal`). |
| `ind_tx` | `BufferRef` taşımaz | Eleman düşer, sayaç artar; L2 o slotun eksik geri bildirimini olağan DTX sayar |
| `rx_chunk` | `BufferRef` taşımaz | Eleman yazılmaz; sığmayan aralık sonraki yazmada kayıp bildirilir, hücre yokken unutulur |
| `tx_slot` | `BufferRef` taşımaz | Eleman düşer; slotu `radio-tx` `SlotMissed` ile bildirir |
| `grid_free` | `BufferRef` taşımaz | Tasarım hatası (`fatal`): 4 numara 8 yere sığar |

`ind_ul` derinliği (hesap): PUSCH başına en çok 3 eleman (Crc, RxData veya Error, Uci), PUCCH başına 2 (Uci, Error), mesaj başına 1 → UL slotunda 8·3 + 32·2 + 1 = 89, S slotunda 65. `ran-slot` durursa yeni istek de gelmez; boşaltılmamış sonuçlar en çok 8 ardışık slota (k − 4 … k + 3) aittir. DDDSU'da bu aralıkta 2 S + 2 UL slotu vardır: 308 < 512.

**Tampon sahipliği: tek model, başvuru sayacı.** Sayaç blok başındadır (`src/common/buffer`).
- Thread içinde `BufferPtr` (RAII), halkada `BufferRef` taşınır. Her `BufferRef` tam bir başvuru hakkıdır. Gönderen onu `share()` (sayaç + 1) veya `release()` (kendi hakkını verir) ile üretir; alan `BufferPtr::adopt()` ile üstlenir.
- Halkadan alınan her `BufferRef` tam bir kez üstlenilir; mesaj geç, geçersiz veya atlanmış olsa da.
- TB baytları yayımlandıktan sonra değişmez. Yeni TB her zaman yeni bloka yazılır; HARQ süreci eski bloku üzerine yazarak kullanmaz.
- Bir havuzdan yalnızca sahip thread blok alır: `tb_dl` → `ran-slot`, `tb_ul` → L1'in `ind_ul`'a yazan thread'i (`CpuL1`'de `l1-ul`). Sayacı sıfırlayan thread bloku havuzun tek atomik iade yığınına koyar; sahip oradan alır. Sahip thread bunun istisnasıdır: kendi bıraktığı son hakta bloku atomik işlem yapmadan yerel serbest listesine koyar (`platform.md` 4.1). İade halkası yoktur.

| Adım | Sayacı tutanlar |
|---|---|
| DL yeni TB: `ran-slot` bloku yazar | DL HARQ süreci (1) |
| `TxDataRequest`: `share()` | HARQ süreci + L1 (2) |
| `l1-dl` PDSCH'i kodladı veya slotu atladı | HARQ süreci (1) |
| DL yeniden iletim | Yeniden `share()`; kopya yok |
| ACK, iletim sınırı veya UE silme | HARQ süreci bırakır; L1 hâlâ okuyorsa bloku son bırakan L1'dir |
| UL yeni TB: `l1-ul` `tb_ul` alır | L1 HARQ kaydı (RNTI, harq_id) (1) |
| LDPC arka ucu CB bitlerini bloka yazar | Aynı; arka uç sayaca dokunmaz, blok tamamlanma gelene kadar kayıtla yaşar |
| CRC hatası | HARQ kaydı (1); çözülmüş CB'ler blokta kalır, yeniden iletim eksikleri yazar |
| TB CRC doğru | `release()` ile `RxDataEntry` → `ran-slot` (1); RLC/PDCP görünümleri sayacı artırır |
| `new_data`, `HarqRelease`, Stop | HARQ kaydı bloku ve yumuşak tamponu bırakır; çözme sürüyorsa tamamlanma geldikten sonra |

- İşçiler aynı bloka kilitsiz yazabilir: CB başına yazılan `out_bits` = (A + 24)/C bittir (C > 1; CRC24B yazılmaz, 4.1) ve [214] 5.1.3.2 formülü bunu 8'in katı yapar (hesap); aralıklar bayt sınırında ayrıktır. C = 1'de tek CB, TB'yi ve CRC'sini yazar.
- Blok başlığı ile TB baytları ayrı 64 baytlık satırlardadır (`platform.md` 4.1); GPU'nun yazdığı satıra CPU'nun başvuru sayacı düşmez.
- Blok boyu ≥ TBS/8 + 3 bayt (TB CRC dahil): en büyük TB için 14084 bayt < 16384.
- **`tb_ul` havuzu 800 blok** (hesap: 800 · 16384 = 13,1 MB). L1 en kötü durumda 544 blok tutar: CRC'si tutmamış her HARQ süreci için 1 (`max_ue` 32 · 16 = 512; süreç bırakılana kadar süre sınırı yoktur), çözülürken ayrılan kayıtlar 16 (2 UL slotu · 8), halkada bekleyen `RxData` 16 (2 UL slotu · 8). Kalan 256 blok RLC, PDCP ve N3 kuyruğu içindir (`ran-protocols.md` 9.3).
- L2, UE silinince veya UL HARQ süreci bırakılınca `HarqRelease` gönderir.

**UL HARQ kaydının yaşamı.** Sahibi `l1-ul`, anahtarı (RNTI, harq_id):

| Olay | Kayıt yok | Kayıt var, çözme yok | Kayıt var, çözülüyor |
|---|---|---|---|
| PUSCH algılandı, `new_data = true` | Kayıt açılır: yumuşak tampon sıfırlanır, `tb_ul` alınır, çözülür | Eski blok bırakılır, tampon sıfırlanır, yeni blok alınır | Eski kayıt ayrılır, yenisi açılır |
| PUSCH algılandı, `new_data = false` | Kayıt **aynı biçimde açılır**; RV, `tb_size_bytes` ve `ldpc_base_graph` PDU'dan alınır | Birleştirilir; çözülmemiş CB'ler çözülür. Blok yoksa alınır | Algılamaya bakılmadan `InvalidPdu`, `NotProcessed` |
| PUSCH DTX | Kayıt açılmaz | `new_data = true`: kayıt bırakılır; `false`: değişmez | `new_data = true`: kayıt ayrılır; `false`: bu hücreye gelinmez |
| `tb_ul` boş | Kayıt bloksuz açılır, LLR'ler tampona yazılır, çözülmez | Birleştirilir, çözülmez | Yeni kayıt bloksuz açılır |
| `HarqRelease` | Etkisiz | Blok ve tampon hemen bırakılır | Kayıt ayrılır |

- `new_data = false`, kaydı olmayan süreçte hata değildir: ilk iletim DTX, geç istek veya boş havuz nedeniyle kaydedilmemiş olabilir. L1 gelen RV ile çözer; RV 0 değilse çözülmeyebilir ve sonuç olağan `tb_ok = false`'tur. L2 kaydı olmayan süreçte RV 0 seçer (6.3, `DetState`).
- `new_data = false` iken `tb_size_bytes`, `ldpc_base_graph` veya `tbs_lbrm_bytes` kayıtla uyuşmazsa `InvalidPdu`, `NotProcessed`; kayıt değişmez.
- Aynı istekte bir süreci ikinci kez adlandıran PUSCH, NDI'si ne olursa olsun `InvalidPdu` ve `NotProcessed`'dur (UCI'si de). İlk PUSCH'a ve kayda dokunmaz; ilki geçersiz veya DTX olsa da böyledir.
- Bunun dışında geçersiz bir PUSCH `new_data = true` ise sürecin eski kaydı bırakılır.
- `tb_ul` boşsa `pusch.state = Present`, `tb_ok = false` ve `PoolExhausted`. LLR'ler korunduğundan L2 RV sırasını sürdürür.
- Boş yumuşak tampon yoksa kayıt açılmaz, TB çözülmez: `pusch.state = NotProcessed`, `tb_ok = false`, `RxData` yok, sayaç artar.
- Bütün CB'ler `Ok` iken TB CRC'si tutmazsa çözüldü işaretlerinin tümü silinir; sonraki iletimde bütün CB'ler yeniden çözülür. `CrcEntry.cb_ok_mask` o iletimin sonucunu gösterir.
- **Etkin satır kümesi kayıttadır** (4.1). LLR'ler tampona yazıldığı anda o iletimin satırları kümeye eklenir; `tb_ul` boş olsa veya çözme süre sınırında kesilse de. Yeni kayıtta küme yalnız o iletimin satırlarıdır. DTX, `Late` ve `NotProcessed`'da LLR yazılmadığından küme değişmez. `LdpcJob.active_rows` gönderimde bu değerin kopyasıdır.
- **Ayırma:** kayıt arama tablosundan hemen çıkar, aynı (RNTI, harq_id) yeni kayıt açabilir. `LdpcJob.cancel` konur; başlamamış CB'ler atlanır, süren CB yineleme sınırında bırakılır (CPU'da ≤ 27 µs (hesap: 40 bin çevrim / 1,5 GHz); her arka uçta ≤ 300 µs, 4.1). Arka uç bloka yazarken bellek bırakılmaz: tamamlanma gelince `l1-ul`, `CrcEntry`'yi (`NotProcessed`, `tb_ok = false`) yazar, `RxData` üretmez, sonra bloku ve tamponu bırakır.

### 6.2 Mesajlar

| Mesaj | Yön | Ne zaman |
|---|---|---|
| `PhyControlRequest` (Config, Start, Stop) | L2→L1 | Config: IDLE veya CONFIGURED; Start: CONFIGURED; Stop: RUNNING |
| `ControlResponse` | L1→L2 | Her kontrol isteğine bir yanıt; Stop'ta yayın durduktan sonra |
| `SlotIndication` | L1→L2 | Slot n − 1'in son örneği alınınca, `radio-rx` thread'inden (6.1); n + `dl_lead_slots` + 1 için çizelgeleme tetiği |
| `DlTtiRequest` | L2→L1 | Her DL/S slotu, boş olsa da |
| `TxDataRequest` | L2→L1 | PDSCH varsa |
| `UlTtiRequest` | L2→L1 | Her UL/S slotu, boş olsa da |
| `UlDciRequest` | L2→L1 | UL izni varsa; `DlSlotRequest` içinde, DCI'nin yayınlandığı slotla |
| `CrcEntry` | L1→L2 | Alınan her `PuschPdu` için tam bir tane; DTX, süre sınırı, geç istek, geçersiz PDU, `HarqRelease` ve Stop'ta da |
| `RxDataEntry` | L1→L2 | `tb_ok` ise |
| `UciEntry` | L1→L2 | Alınan her `PucchPdu` ve UCI taşıyan her `PuschPdu` için tam bir tane; aynı durumlarda da. LDPC çözmeyi beklemez (5.4) |
| `RachEntry` | L1→L2 | Algılanan her öndizi için |
| `ErrorIndication` | L1→L2 | Hata |
| `SrsIndication` | L1→L2 | Tür numarası ayrılmıştır, ilk sürümde üretilmez |

L1→L2 mesajlarının tümü `PhyIndication` ile taşınır; bir eleman bir olaydır.

- `Dtx` ve `NotProcessed`'da da `UciPart.n_bits`, istenen bit sayısıdır; 0 yalnız istenmeyen parçadadır.
- `UlDciRequest` listesi boşsa, `TxDataRequest` listesi ve `pdsch` boşsa o parça yoktur; `slot`'una bakılmaz.
- `TxSlot.tx_active_mask`: slotun DL sembollerinin alt kümesidir ve sinyal taşıyan her sembolü içerir. Maskede olmayan sembolün örnekleri 0'dır. `CpuL1`, hiçbir PDU'nun istemediği DL sembolünü maskeye koymaz ve modüle etmez; reddedilen PDU'nun sembolü maskede kalabilir, örnekleri 0'dır.

Durum makinesi: `IDLE → CONFIGURED → RUNNING → CONFIGURED`.

### 6.3 Alanlar

```cpp
// --- Ortak türler -----------------------------------------------------------
// src/common/time : SlotPoint {hsfn, sfn, slot}, SampleTime          tek tanımları platform.md 4'te
// src/common/buffer: BufferRef {block, offset, len}: tam bir başvuru hakkı (6.1); StaticVector

enum class DetState  : uint8_t { Dtx, Present, NotProcessed };     // NotProcessed: L1 bakmadı (geç istek, geçersiz PDU, iptal, Stop)
enum class CrcStatus : uint8_t { NotPresent, Fail, Ok };           // NotPresent: CRC'siz kodlama (≤ 11 bit)
struct Detection { DetState state; float margin_db; };             // margin = 10·log10(ölçüt / eşik); < 0 → Dtx

inline constexpr size_t kMaxPdcch = 3, kMaxDci = 16, kMaxPdsch = 8, kMaxCsiRs = 4, kMaxReserved = 8,
                        kMaxPusch = 8, kMaxPucch = 32, kMaxPrach = 4, kMaxPeriodicCsiRs = 8,
                        kMaxHarqRelease = 32, kMaxUciBytes = 32;   // karar; kMaxCb api'de değildir (4.1)

struct FreqAlloc  { uint8_t type; uint16_t start_vrb, n_vrb; std::array<uint8_t, 14> vrb_bitmap; };  // type 0: bitmap, 1: start/n
struct ReservedRe { uint16_t start_crb, n_rb, symbol_mask, re_mask; };         // re_mask: RB içi 12 bit

// --- Yapılandırma -----------------------------------------------------------
struct TddPattern { uint8_t period_slots, dl_slots, dl_symbols, ul_slots, ul_symbols; };
struct CsiRsPdu   { uint16_t start_crb, n_rb; uint8_t type, row; uint16_t freq_bitmap;
                    uint8_t l0, l1, cdm_type, density; uint16_t scrambling_id; float power_offset_db; };
struct PeriodicCsiRs { CsiRsPdu pdu; uint16_t period_slots, offset_slots; };
struct SsbConfig {
  uint8_t  period_ms, position_bitmap, half_frame;
  uint16_t offset_to_point_a;       // 15 kHz RB
  uint8_t  k_ssb;                   // 15 kHz alt taşıyıcı, 0–23
  uint32_t mib;                     // ilk BCCH-BCH iletisi, 24 bit; SFN alanı 0 (2.1)
  float    pss_offset_db;
};
struct PrachConfig { uint8_t config_index, format, zcz_config, n_fdm, restricted_set, scs_mu;
                     uint16_t root_sequence_index, freq_start_crb; };          // UL BWP başı + msg1-FrequencyStart

struct ConfigRequest {
  uint16_t phys_cell_id;
  uint32_t dl_carrier_center_arfcn, ul_carrier_center_arfcn;   // f0; TDD'de eşit
  uint32_t dl_point_a_arfcn, ul_point_a_arfcn;                 // CRB0, 0. alt taşıyıcı
  uint32_t ssb_arfcn;               // SSB'nin 120. alt taşıyıcısı (SS_REF)
  uint16_t offset_to_carrier;       // N_grid,start: Point A'dan ilk kullanılabilir RB'ye, 30 kHz RB
  uint16_t carrier_n_rb;            // 51 | 106
  uint8_t  scs_mu;                  // 1
  uint32_t sample_rate_hz; uint16_t fft_size;
  uint8_t  n_tx, n_rx;              // 1, 1 (test: n_rx = 2)
  uint32_t n_ta_offset_tc;          // 25600
  uint8_t  dl_lead_slots;
  uint8_t  dmrs_type_a_position;    // 2 | 3
  TddPattern  tdd;
  SsbConfig   ssb;
  PrachConfig prach;
  StaticVector<PeriodicCsiRs, kMaxPeriodicCsiRs> periodic_csi_rs;
  float    dl_rms_dbfs;
  uint16_t max_ue; uint8_t ul_harq_processes;   // 16
  uint8_t  ldpc_max_iterations;                 // 8; aşırı yükte L1 düşürür (5.4)
};

// --- DL istekleri -----------------------------------------------------------
struct SsbPdu   { uint8_t block_index; uint32_t mib; };        // 24 bit; SFN alanını L1 yazar
struct DciPdu {
  uint16_t rnti, scrambling_id, scrambling_rnti;
  uint8_t  cce_index, aggregation_level;
  float    power_offset_db;
  uint16_t payload_bits; std::array<uint8_t, 18> payload;   // azami 140 bit = K_IL,max 164 − CRC 24, [212] 5.3.1.1
};
struct PdcchPdu {
  uint16_t bwp_start_crb, bwp_size;
  uint8_t  start_symbol, n_symbols;
  uint64_t freq_domain_bitmap;      // 6 RB; coreset0'da yok sayılır
  uint8_t  cce_reg_mapping, reg_bundle_size, interleaver_size; uint16_t shift_index;
  uint8_t  coreset_type;            // coreset0 | other
  uint8_t  precoder_granularity;
  StaticVector<DciPdu, kMaxDci> dci;
};
struct PdschPdu {
  uint16_t rnti, pdu_index; bool new_data;                  // yeniden iletimde TBS/BG yeniden hesaplanmaz
  uint16_t bwp_start_crb, bwp_size;
  uint8_t  mcs_index, mcs_table, qam_order; uint16_t code_rate_x10240;
  uint8_t  rv; uint32_t tb_size_bytes; uint8_t tb_scaling, ldpc_base_graph;   // tb_scaling: 2.3
  uint32_t tbs_lbrm_bytes;                                  // L2 hesaplar (4.1); DL'de 0 geçersiz
  uint16_t data_scrambling_id; uint8_t n_layers;            // 1
  uint8_t  ref_point;               // crb0 | coreset0 (yalnız Type0-PDCCH CSS + SI-RNTI)
  uint16_t dmrs_symbol_mask; uint8_t dmrs_type; uint16_t dmrs_scrambling_id;
  uint8_t  n_scid, n_cdm_groups_no_data; uint16_t dmrs_ports;
  FreqAlloc freq;
  bool     vrb_interleaved; uint8_t vrb_bundle_size;        // 2 | 4
  uint8_t  vrb_context;             // dedicated | css | type0_css
  uint16_t coreset_start_prb;       // N_start^CORESET (css, type0_css)
  uint16_t n_bwp_init_rb;           // CORESET0 boyu; yoksa ilk DL BWP boyu (css, type0_css)
  uint8_t  start_symbol, n_symbols;
  bool     rate_match_ssb;
  StaticVector<ReservedRe, kMaxReserved> reserved;          // CSI-RS, ZP CSI-RS, CORESET
  float    power_offset_db;
};
struct DlTtiRequest {
  SlotPoint slot;
  StaticVector<SsbPdu, 1>           ssb;                    // SSB slotunda zorunlu
  StaticVector<PdcchPdu, kMaxPdcch> pdcch;                  // DL atamaları
  StaticVector<PdschPdu, kMaxPdsch> pdsch;
  StaticVector<CsiRsPdu, kMaxCsiRs> csi_rs;                 // periyodik olmayan
};
struct TxTb          { uint16_t pdu_index; BufferRef tb; };  // PdschPdu.pdu_index ile eşleşir; len = tb_size_bytes
struct TxDataRequest { SlotPoint slot; StaticVector<TxTb, kMaxPdsch> tbs; };
struct UlDciRequest  { SlotPoint slot; StaticVector<PdcchPdu, kMaxPdcch> pdcch; };   // UL izinleri; slot: DCI'nin yayın slotu
struct DlSlotRequest { DlTtiRequest dl_tti; UlDciRequest ul_dci; TxDataRequest tx_data; };   // tek halka elemanı

// --- UL istekleri -----------------------------------------------------------
struct PuschUci {
  uint16_t harq_bits, csi1_bits, csi2_bits;                 // HARQ sayısı UL DAI'ye göre
  uint8_t  beta_offset_harq, beta_offset_csi1, beta_offset_csi2;   // [213] 9.3 indeksleri; csi1_bits > 0 ise harq
                                                            // indeksi harq_bits = 0 iken de geçerli (3.3)
  uint8_t  alpha_scaling;                                   // 0…3 → 0,5 / 0,65 / 0,8 / 1
};
struct PuschPdu {
  uint32_t handle; uint16_t rnti; uint8_t harq_id; bool new_data;
  uint16_t bwp_start_crb, bwp_size;
  uint8_t  mcs_index, mcs_table, qam_order, rv; uint16_t code_rate_x10240;
  uint32_t tb_size_bytes; uint8_t ldpc_base_graph;
  uint32_t tbs_lbrm_bytes;                                  // L2 hesaplar (4.1); 0: LBRM kapalı
  uint16_t data_scrambling_id;
  uint16_t dmrs_symbol_mask; uint8_t dmrs_type; uint16_t dmrs_scrambling_id;
  uint8_t  n_scid, n_cdm_groups_no_data; uint16_t dmrs_ports;
  FreqAlloc freq; uint8_t start_symbol, n_symbols;
  bool     freq_hopping; uint16_t second_hop_prb;
  PuschUci uci;
};
struct PucchPdu {
  uint32_t handle; uint16_t rnti; uint8_t format;
  uint16_t bwp_start_crb, bwp_size, start_prb;
  uint16_t n_rb;                    // F2: UE'nin kullandığı gerçek sayı, MAC hesaplar (3.4); F0/F1: 1
  uint8_t  start_symbol, n_symbols;
  bool     freq_hopping; uint16_t second_hop_prb;
  uint8_t  group_hopping; uint16_t hopping_id; uint8_t initial_cyclic_shift, occ_index;
  uint16_t data_scrambling_id, dmrs_scrambling_id;
  uint8_t  sr_bits;                 // F0/F1: 0 | 1; F2: ⌈log2(K+1)⌉
  uint16_t harq_bits, csi1_bits, csi2_bits;
};
struct PrachPdu     { uint8_t format, start_symbol, n_occasions_time, fd_occasion; };
struct HarqRelease  { uint16_t rnti, harq_mask; };          // yumuşak tampon + tb_ul bloku bırakılır (6.1)
struct UlTtiRequest {
  SlotPoint slot;
  SlotPoint pusch_due;              // PUSCH sonuçlarının gerektiği tik, k* (5.4); pusch boşsa anlamsız
  StaticVector<PuschPdu, kMaxPusch> pusch;                  // öncelik sırasıyla: Msg3, UCI taşıyanlar, kalanlar
  StaticVector<PucchPdu, kMaxPucch> pucch;
  StaticVector<PrachPdu, kMaxPrach> prach;
  StaticVector<HarqRelease, kMaxHarqRelease> harq_release;  // PDU'lardan önce işlenir
};

// --- Kontrol istekleri --------------------------------------------------------
struct PhyControlRequest {
  enum class Type : uint8_t { Config, Start, Stop } type;
  ConfigRequest config;             // yalnız Config
};

// --- L1 → L2 bildirimleri -------------------------------------------------------
enum class ErrorCode : uint8_t { Ok, InvalidState, InvalidConfig, SfnOutOfSync, MsgSlotErr, BchMissing,
                                 InvalidSfn, UlDciErr, TxErr, LateRequest, InvalidPdu, PoolExhausted,
                                 SlotMissed };                            // 6.4
enum class MessageId : uint8_t { Config, Start, Stop, DlTti, UlDci, TxData, UlTti };

struct SlotIndication {             // havadaki slot PhyIndication.slot
  SlotPoint target;                 // çizelgelenecek slot = slot + dl_lead_slots + 1
  uint64_t  air_start_sample;       // slot başlangıcı, RX örnek sayacı
  uint64_t  mono_ns;                // bildirimin üretildiği an, CLOCK_MONOTONIC
};
struct CrcEntry {
  uint32_t  handle; uint16_t rnti; uint8_t harq_id;
  bool      tb_ok;                  // Dtx ise false
  Detection pusch;                  // Dtx: DMRS algılanmadı. Dtx ve NotProcessed: birleştirme ve çözme yapılmadı
  bool      deadline_hit;           // süre sınırında çözülmemiş CB kaldı (5.4)
  uint8_t   n_cb; uint16_t cb_ok_mask; uint8_t ldpc_iterations;   // en büyük yineleme
  float     sinr_db, rsrp_dbfs, rssi_dbfs, cfo_hz; int32_t timing_offset_ns;
};
struct RxDataEntry { uint32_t handle; uint16_t rnti; uint8_t harq_id; BufferRef tb; };   // yalnız tb_ok
struct UciPart {                    // ayrı kodlanan her parça için ayrı güven
  uint16_t  bit_offset, n_bits;     // UciEntry.payload içinde; n_bits = 0: parça yok
  CrcStatus crc;
  Detection detection;
};
struct UciEntry {
  uint32_t handle; uint16_t rnti;
  enum class Source : uint8_t { PucchF0, PucchF1, PucchF2, Pusch } source;
  UciPart  harq, sr, csi1, csi2;    // bit değeri 1 = ACK / pozitif SR
  std::array<uint8_t, kMaxUciBytes> payload;
  float    sinr_db, rssi_dbfs; int32_t timing_offset_ns;
};
struct RachEntry { uint8_t start_symbol, fd_occasion, preamble_index;
                   uint16_t timing_advance; float snr_db, power_dbfs; };     // slot: öndizinin başladığı slot
enum class PduType : uint8_t { None, ConfigField, Ssb, Pdcch, Pdsch, CsiRs, Pusch, Pucch, Prach };
struct ErrorIndication { MessageId message; ErrorCode code; PduType pdu_type; uint16_t rnti; uint32_t pdu; };   // aşağıda
struct ControlResponse { MessageId message; ErrorCode code; };               // Config / Start / Stop yanıtı

struct PhyIndication {
  enum class Type : uint8_t { Slot, Crc, RxData, Uci, Rach, Error, Control } type;
  SlotPoint slot;                   // olayın ait olduğu slot
  union {
    SlotIndication  slot_tick;
    CrcEntry        crc;
    RxDataEntry     rx_data;
    UciEntry        uci;
    RachEntry       rach;
    ErrorIndication error;
    ControlResponse control;
  };
};
static_assert(std::is_trivially_copyable_v<PhyIndication> && sizeof(PhyIndication) <= 128);
static_assert(std::is_trivially_copyable_v<DlSlotRequest> && std::is_trivially_copyable_v<UlTtiRequest>);
```

**Bit sırası:**

| Alan | Kural |
|---|---|
| `DciPdu.payload` | Bit dizisi, ilk bit en anlamlı: DCI'nin i. biti (a_i, [212] 7.3.1) bayt ⌊i / 8⌋'in 2^(7 − i mod 8) ağırlıklı bitidir. `payload_bits`'ten sonraki bitler 0 |
| `symbol_mask`, `dmrs_symbol_mask`, `tx_active_mask` | Küme maskesi: bit l (ağırlığı 2^l) = slottaki OFDM sembolü l, 0–13; 1: sembol kümede |
| `re_mask`, `CsiRsPdu.freq_bitmap` | Küme maskesi: bit k = RB içi alt taşıyıcı k, 0–11 (0 en düşük frekans). `freq_bitmap`'te bit i = b_i ([211] 7.4.1.5.3) |
| `dmrs_ports` | Küme maskesi: bit p = port 1000 + p (PDSCH) veya p (PUSCH); `n_layers` kadar bit 1'dir (ilk sürümde bir) |
| `FreqAlloc.vrb_bitmap` | Bit dizisi, ilk bit en anlamlı: VRB n, bayt ⌊n / 8⌋'in 2^(7 − n mod 8) ağırlıklı bitidir; `bwp_size`'dan sonraki bitler 0. DCI'nin RBG bitmap'i **değildir**: RBG boyu (`rbg-Size`, [214] 5.1.2.2.1, 6.1.2.2.1) yalnız L2'de bilinir, L2 her RBG'nin bitini VRB'lerine açar. 14 bayt = 112 bit ≥ 106 VRB |
| `SsbPdu.mib`, `SsbConfig.mib` | 24 bitlik dizinin tam sayı değeri: a_i ([212] 7.1.1), 2^(23 − i) ağırlıklı bittir; bit 24–31 0 |
| `SsbConfig.position_bitmap` | `ssb-PositionsInBurst.inOneGroup` dizisinin tam sayı değeri: SSB i, 2^(7 − i) ağırlıklı bittir. Yalnız SSB 0: 0x80 |
| `UciEntry.payload` | Bit dizisi, ilk bit en anlamlı: bit i, bayt ⌊i / 8⌋'in 2^(7 − i mod 8) ağırlıklı bitidir. Parçalar `bit_offset`'ten başlar |
| TB baytları (`TxTb.tb`, `RxDataEntry.tb`) | Bit dizisi, ilk bit en anlamlı (4.1) |
| `PdcchPdu.freq_domain_bitmap` | `coreset_type = other`: RRC'nin 45 bitlik `frequencyDomainResources` dizisinin tam sayı değeri: grup g (6 RB), 2^(44 − g) ağırlıklı bittir; bit 45–63 0. Grup 0'ın ilk RB'si CRB 6·⌈`bwp_start_crb` / 6⌉'dır, gruplar artan PRB sırasındadır ([213] 10.1); ilk bitin en anlamlı olduğu [331] 6.3.2'dedir. `coreset_type = coreset0`: alan **yok sayılır** (karar); CORESET0, `bwp_start_crb`'den başlayan `bwp_size` RB'nin tamamıdır, 6 RB'lik CRB ızgarasına hizalı olması gerekmez |

**RB'lerin başlangıcı** (karar). Alanın adı, neye göre sayıldığını söyler; `n_*` alanları boydur. Izgaradaki PRB = CRB − `offset_to_carrier`.

| Sonek | 0. RB | Alanlar |
|---|---|---|
| `_crb` | Point A (ortak RB) | `bwp_start_crb`; `ReservedRe.start_crb`; `CsiRsPdu.start_crb` (RRC `startingRB`, [331] 6.3.2); `PrachConfig.freq_start_crb` |
| `_prb` | Aynı mesajın BWP'sinin ilk RB'si, `bwp_start_crb` | `coreset_start_prb`; `PuschPdu.second_hop_prb`; `PucchPdu.start_prb`, `second_hop_prb` (RRC `startingPRB`, `secondHopPRB`) |
| `_vrb` | Aşağıda | `FreqAlloc.start_vrb`, `vrb_bitmap` |

- **VRB 0** ([214] 5.1.2.2, 6.1.2.2): PUSCH'ta ve `vrb_context = dedicated` PDSCH'te BWP'nin ilk RB'sidir. `css` ve `type0_css` PDSCH'te DCI'nin geldiği CORESET'in ilk RB'sidir; `coreset_start_prb`'yi **L1 ekler** (2.3). L2 her durumda DCI'nin RIV'indeki RB_start'ı olduğu gibi yazar; RAR, SIB1, çağrı ve Msg4'te ofset eklerse tahsis iki kez kayar.
- Tip 0 (`vrb_bitmap`) yalnız `dedicated`'dadır, `vrb_interleaved = false` ve `freq_hopping = false` iken; DCI 1_0 ve 0_0 her zaman tip 1'dir. Aksi `InvalidPdu`.
- **PDU'ların ayrıklığı L2'nin sorumluluğudur** (karar): bir slottaki SSB, PDCCH, PDSCH ve CSI-RS (periyodik olan dahil) ortak RE kullanamaz. L1 bunu denetlemez ve bu yüzden `InvalidPdu` üretmez; PDSCH'te aradığı çakışma yalnız SSB ile ve PDU'nun kendi `reserved` alanı iledir (2.3).
- Slotun UL sembolleri dışına taşan PUSCH, PUCCH veya PRACH `InvalidPdu`'dur; esnek semboller UL sayılmaz.
- **PRACH:** `freq_start_crb` = UL BWP'nin ilk CRB'si + `msg1-FrequencyStart`. BWP başlangıcını L2 bir kez, yapılandırmayı kurarken ekler; `PrachPdu` BWP taşımaz. n_RA = `fd_occasion` anı, ızgaranın 12·(`freq_start_crb` + 12·n_RA − `offset_to_carrier`) + k̄ numaralı alt taşıyıcısından başlar (L_RA = 139, 30 kHz: 12 RB, k̄ = 2; [211] 5.3.2, Tablo 6.3.3.2-1). `/tests/vectors/uplink/prach.vec`'in bütün örnekleri, BWP'si taşıyıcının başında olmayan `a2_40mhz/fd1` dahil, bu formülle sınanır.
- `second_hop_prb`, ikinci atlamanın ilk RB'sidir; PUSCH'ta (RB_start + RB_offset) mod `bwp_size` ([214] 6.3.1), hesabı L2 yapar. `freq_hopping = false` iken yok sayılır. Atlama slot içidir.

**`dl_lead_slots`:** 1–4: `tx_slot` 8 yerlidir; L1 havadaki slottan `dl_lead_slots` + 2 ileriye kadar yazar, `radio-tx` bir slot geride olabilir ve gönderdiği slotu `transmit()` dönene kadar halkada tutar (hesap: `dl_lead_slots` + 4 ≤ 8).

**Kodlu alanlar** (karar). Sabitleri `src/phy/api/messages.h`'dedir; sayı yerine sabit kullanılır. Alan [FAPI-M]'de varsa sayısı oradandır.

| Alan | Değerler | Kaynak |
|---|---|---|
| `FreqAlloc.type` | 0: bitmap, 1: başlangıç ve boy | [FAPI-M] `resourceAlloc` |
| `CsiRsPdu.type` | 0: TRS, 1: NZP, 2: ZP | [FAPI-M] `CSIType` |
| `cdm_type` | 0: yok, 1: fd-CDM2, 2: cdm4-FD2-TD2, 3: cdm8-FD2-TD4 | [FAPI-M] `CDMType`; sıra [331] 6.3.2 `cdm-Type` |
| `density` | 0: 0,5 çift CRB; 1: 0,5 tek CRB; 2: 1; 3: 3 | [FAPI-M] `FreqDensity` |
| `PrachConfig.format`, `PrachPdu.format` | 4: A1, 5: A2, 6: A3, 7: B1, 8: B4, 9: C0, 10: C2, 11: A1/B1, 12: A2/B2, 13: A3/B3 | [FAPI-M] `prachFormat` |
| `restricted_set` | 0: yok, 1: A, 2: B | [FAPI-M] `restrictedSetConfig` |
| `cce_reg_mapping` | 0: serpiştirmesiz, 1: serpiştirmeli | [FAPI-M] `CceRegMappingType` |
| `coreset_type` | 0: `coreset0`, 1: `other` | [FAPI-M] `CoreSetType`; aşağıdaki not |
| `precoder_granularity` | 0: REG demeti, 1: bitişik tüm RB'ler | [FAPI-M] `precoderGranularity` |
| `mcs_table` | 0, 1, 2: [214] Tablo 5.1.3.1-1, -2, -3 | [FAPI-M] `mcsTable` |
| `ref_point` | 0: `crb0`, 1: `coreset0` | [FAPI-M] `refPoint` |
| `vrb_context` | 0: `dedicated`, 1: `css`, 2: `type0_css` | karar; `/tests/vectors/downlink` ile aynı |
| `tb_scaling` | 0, 1, 2: S = 1; 0,5; 0,25 | [214] Tablo 5.1.3.2-2, DCI alanının değeri |
| `dmrs_type` | 1, 2: yapılandırma tipi | [211] 7.4.1.1.2 (3GPP numarası; [FAPI-M] 0, 1 kullanır) |
| `group_hopping` | 0: neither, 1: enable, 2: disable | [331] 6.3.2 `pucch-GroupHopping` sırası; `/tests/vectors/uplink` ile aynı |
| `alpha_scaling` | 0–3: 0,5; 0,65; 0,8; 1 | [FAPI-M] `AlphaScaling` |

- **`coreset_type` ve DMRS:** [FAPI-M]'in bu alandaki parantez içi DMRS açıklaması terstir (0'da CRB0, 1'de CORESET der) ve ona uyulmaz. Kural [211] 7.4.1.3.2'dedir: CORESET0'da CORESET'in ilk RB'si, diğerlerinde CRB0 (2.2).
- **`DciPdu.scrambling_id`** hem karıştırmanın n_ID'si ([211] 7.3.2.3) hem DMRS'in N_ID'sidir ([211] 7.4.1.3.1). İkisi yalnız `pdcch-DMRS-ScramblingID` verilmiş bir CORESET'teki ortak arama uzayında ayrılır: n_ID hücre kimliği, N_ID o alandır. Mesaj bunu anlatamaz. Bu yüzden ortak arama uzayları yalnız CORESET 0'dadır (karar); CORESET 0 `ControlResourceSet` IE'siyle kurulmaz ([331] 6.3.2) ve iki kimliği de hücre kimliğidir.

**Diğer alanlar:**

| Alan | Kural |
|---|---|
| `TxTb.tb`, `RxDataEntry.tb` | `len` = o PDU'nun `tb_size_bytes`'ı; pencerede TB CRC'si yoktur, blokta pencerenin ardında olabilir |
| `RxChunk` | `time`: `first_sample`'ın örnek zamanı. `first_sample`: slotun başından sayılan sıra (0 … slot boyu − 1); slotun başı, N_TA,offset kadar erken alınmış UL çerçevesine göredir (1.6). `count`: örnek sayısı; parça slot sınırını aşmaz. `lost`: bu `count` örnekten eksik olanlar; > 0 ise belleğe yazılmamıştır (`platform.md` 3.5) |
| `TxSlot.time` | Slotun ilk örneğinin zamanı |
| `ErrorIndication.rnti` | Hatalı PDU'nun veya DCI'nin RNTI'si; yoksa 0 |
| `ErrorIndication.pdu` | `pdu_type`'a göre: aşağıdaki tablo |

| `pdu_type` | `pdu` | Ne zaman |
|---|---|---|
| `None` | 0 | Hata mesajın tamamınındır: `LateRequest`, `SlotMissed`, `MsgSlotErr`, `SfnOutOfSync`, … |
| `ConfigField` | Alanın `ConfigRequest`'teki bildirim sırası, 1'den; `tdd`, `ssb`, `prach` ve `periodic_csi_rs` birer alandır | `InvalidConfig`; `ControlResponse`'tan hemen önce `ind_dl`'ye yazılır |
| `Pusch`, `Pucch` | `handle` | `InvalidPdu`, `PoolExhausted` |
| `Pdsch` | `pdu_index` | `InvalidPdu` |
| `Pdcch` | 256 · (`pdcch` listesindeki sıra) + (`dci` listesindeki sıra); liste `message`'a göre `DlTti` veya `UlDci`'dedir. CORESET geçersizse her DCI'si için bir tane | `InvalidPdu` |
| `Ssb`, `CsiRs`, `Prach` | Listedeki sıra | `InvalidPdu` |

**PDCCH'de `InvalidPdu`.** CORESET geçersizse her DCI'sı için: BWP taşıyıcının ya da CORESET BWP'nin dışında; RB yok; `freq_domain_bitmap`'in 45–63. bitlerinden biri dolu; sembol sayısı 1–3 değil ya da slotu aşıyor; kodlu alan tanımsız; serpiştirmesizde L ≠ 6; serpiştirmelide L ∉ {2, 6} (1 sembol) ya da {sembol sayısı, 6} (2–3 sembol), R ∉ {2, 3, 6} ya da N_REG/(L·R) tam sayı değil ([211] 7.3.2.2); CORESET 0'da serpiştirmeli, L = 6, R = 2, REG demeti ve [213] Tablo 13-4'teki boylar dışı. Tek DCI için: AL ∉ {1, 2, 4, 8, 16}; `cce_index` AL'nin katı değil ya da CORESET'ten taşıyor; yük 12–140 bit dışında; AL 1'de yük 84 bitten uzun (K = A + 24 > E = 108; [212] 5.3.1). `shift_index` = N_ID ve 3 sembol için `pos3` koşulu denetlenmez; L2'nindir.

**PUSCH ölçümleri.** `sinr_db`, `rsrp_dbfs`: RE ve anten başına. `rssi_dbfs`: PRB'ler üzerinden toplam, DMRS sembolleri ve antenler üzerinden ortalama. `Dtx`'te `timing_offset_ns` ve `cfo_hz` anlamsızdır.

Bu blok, 4.1, 5.4, 6.1 ve 6.5'teki bloklarla ve `platform.md` 4'ün bildirimleriyle birlikte g++ 11.4, `-std=c++20 -Wall -Wextra` ile derlenir (x86-64 ve aarch64). Boyutlar: `PhyIndication` 128, `DlSlotRequest` 4824, `UlTtiRequest` 2092, `UlSlotJob` 4208 bayt (`GSTACK_BUFFER_CHECK` = 0).

**`DetState` ve L2'nin işlemi:**

| Durum | Anlam | PUSCH'ta sonraki iletim |
|---|---|---|
| `Present` | Algılandı | `tb_ok = false` ise RV sırası sürer, `new_data = false` |
| `Dtx` | UE göndermedi | Aynı NDI. İlk iletimse RV 0, `new_data = true`; yeniden iletimse aynı RV, `new_data = false` (önceki LLR'ler durur). PDCCH AL artırılır |
| `NotProcessed` | L1 bakmadı; UE göndermiş olabilir | `Dtx` ile aynı; OLLA'ya ve AL'ye yazılmaz |

**UCI geçerliliği.** Bir `UciPart`, `detection.state = Present` ve `crc ≠ Fail` ise geçerlidir; değilse bitleri kullanılmaz. HARQ-ACK parçasının L2'deki anlamı (`ran-protocols.md` 2.3):

| `harq` parçası | L2 | OLLA, PDCCH AL, DTX sayacı |
|---|---|---|
| `Dtx` veya `crc = Fail` | DTX: PDSCH aynı NDI ve RV 0 ile yeniden gönderilir | DTX kuralıyla yazılır |
| `NotProcessed` | PDSCH aynı NDI ve RV 0 ile yeniden gönderilir; **DTX sayılmaz** | Yazılmaz |

| Kaynak | Parçalar | `crc` | `detection` |
|---|---|---|---|
| PUCCH F0, F1 | `harq`, `sr` | `NotPresent` | Dizi enerjisi (3.4) |
| PUCCH F2, ≤ 11 bit | `harq`, `sr`, `csi1`; birlikte kodlandığından aynı değer | `NotPresent` | DMRS + kısa blok korelasyonu (3.4) |
| PUCCH F2, ≥ 12 bit | aynı | `Ok` / `Fail` | DMRS |
| PUSCH | `harq`, `csi1`, `csi2` ayrı kodlanır ([212] 6.3.2) | parçaya göre | `Dtx`: PUSCH DTX veya parçanın korelasyonu eşik altında |

### 6.4 Zaman ve hata sözleşmesi

Bu bölümün süreleri ve son anları `L1Options.realtime = true` içindir; adımlı kipte yerlerini `L1::step` alır (6.5). Hata kodları ve kapanış kuralları iki kipte aynıdır.

- **DL teslim sınırı.** `DlSlotRequest`, slot n için en geç T(n) − (270 + B) µs'de gelmelidir (hesap: yayın kesimi 250 + `radio-tx` uyanması 20 + B). B, mesajdan `tx_slot`'a kadar geçen süredir, L1'in uyanması dahildir (`CpuL1` 20, `CudaL1` 37 µs). Değeri L1 arka ucu bildirir (`L1::dl_budget_us()`, 6.5); her arka ucun üst sınırı ayrıdır (`CpuL1` 220, `CudaL1` 280 µs):

| Arka uç | 40 MHz: B / son an | 20 MHz: B / son an |
|---|---|---|
| `CpuL1` | 220 / T(n) − 490 µs | 120 / T(n) − 390 µs |
| `CudaL1` | 220 / T(n) − 490 µs | 220 / T(n) − 490 µs |
| `CudaL1`, yedek kip (LDPC parçalı, `orin-nx.md` 4.6) | 280 / T(n) − 550 µs | 280 / T(n) − 550 µs |

  GPU'da süreyi bant genişliği değil başlatma, uyanma ve algılama belirler (`orin-nx.md` 4.10). Sınır `dl_lead_slots`'a bağlı değildir. Olağan geliş T(n) − 1250 µs'dir ve bütün sınırlardan en az 700 µs öncedir.
- **280 µs'nin denetimi** (hesap; `CudaL1`'de `ran-slot` ve `l1-dl` ayrı CPU'dadır, birbirini bekletmez):

| `CudaL1`, B = 280 | Mesaj gelişi | T(n) − 550'ye pay | L1 bitişi | Kesime (−270) pay |
|---|---|---|---|---|
| Olağan | −1250 | 700 | −970 | 700 |
| MAC 300 µs | −1050 | 500 | −770 | 500 |
| Her uyanma 150 µs, her tikte MAC 300 µs | −920 | **370** | −527 | **257** |

  Slot başına 280 µs < 500 µs olduğundan gecikme birikmez (20 ardışık tikte aynı değer). `dl_lead_slots = 1` bu kipte kullanılmaz: MAC 300 µs iken mesaj −550'de gelir, pay 0'dır.
- Bu andan önce gelen her mesaj işlenir; tikin veya MAC'in gecikmesine bakılmaz. **Verinin yayımlanması ayrıca L1'in yayın kesimine yetişmesine bağlıdır;** yetişmezse slot kaçar ve L2'ye bildirilir ("Kaçırma davranışı", aşağıda).
- `l1-dl`, sıradaki slotun mesajını en geç T(n) − (250 + B) µs'ye kadar bekler (`Notifier::wait_until`, `SlotClock`). O ana kadar mesaj yoksa slotu kendi durumundan kurar (`CpuL1` ≤ 100 µs, hedef; `CudaL1` ≤ B) ve `LateRequest` yazar. Sonradan gelen mesaj işlenmez, içindeki `BufferRef`'ler bırakılır (6.1); `LateRequest` yinelenmez. `l1-dl` bu andan sonra sıra alır ve mesajı halkada bulursa T(n) − 270 µs'ye kadar onu işler; `LateRequest` yazılmaz.
- **`ran-slot` ve `l1-dl` aynı CPU'daysa** (i7-1355U, CPU 2) üç kural geçerlidir:
  1. İkisi aynı önceliktedir (`SCHED_FIFO`, F80). Aynı öncelikteki thread'ler birbirini kesmez (`sched(7)`); başlamış DL slotu bölünmez.
  2. `ran-slot` her tikin sonunda `sched_yield()` çağırır; bekleyen `l1-dl` sıradaki tikten önce çalışır (`sched_yield(2)`). Biriken tikler art arda işlenmez.
  3. İkisinin `Notifier`'ı `spin_us = 0` ile kurulur: yoklama, eşit öncelikteki diğer thread'i 5 µs bekletirdi ve üreticisi aynı CPU'da olan halkada işe yaramaz.

  Mesajı gelmeyen slotta `l1-dl` T(n) − (250 + B)'de kendi uyanır; `ran-slot` o anda tik n − 1'i işliyorsa sırasını bekler. Tik gecikmesi ile MAC süresinin toplamı 230 µs'yi aşarsa slot T(n) − 270'e yetişmez, kodlanmaz ve `SlotMissed` ile kapanır; SSB ve TRS de yayınlanmaz.

  Dayanak (hesap; 40 MHz; tik başına d = 0–150 µs, bir tik ve bir `l1-dl` uyanmasında 150 µs; DL L1, 20 µs'lik uyanmasıyla 220 µs CPU süresi sayılır; değer, L1'in kesime kalan en küçük payı, µs):

| Durum | F80 / F79 | İkisi F80 | İkisi F80 + sıra bırakma |
|---|---|---|---|
| Tek tikte MAC 300 µs | 100 | 210 | **210** |
| İki ardışık tikte MAC 300 µs | 100 aşılır | 60 | **60** |
| 8 ardışık tikte MAC 300 µs | 620 aşılır | 340 aşılır | **10** |
| `ran-slot` 653 µs geç uyanır (`platform.md` 2.6'da ölçülen en büyük), MAC 100 µs | 93 aşılır | 7 | **107** |
| Aynısı, o tikte MAC 300 µs | 293 aşılır | 293 aşılır | 93 aşılır |

  - MAC'in 300 µs'si sürekli olursa iş 520 µs/slot'tur ve sekizinciden sonraki her tik payı 20 µs daha düşürür: 9. tikte 10 µs aşılır.
  - **En kötü birleşimde kesim aşılır:** her uyanma 150 µs ve her tikte MAC 300 µs aynı anda olursa mesaj T(n) − 720 µs'de gelir, L1 T(n) − 220 µs'de biter ve kesimi 50 µs aşar (hesap; `platform.md` 2.6; uyanma, CPU süresi sayılmadan). O slot aşağıdaki tablonun "L1 kesime yetişmedi" satırıyla kapanır: sıfır slotu, `SlotMissed`; DL TB'leri yeniden gönderilir, zincir durmaz.
  - 20 MHz'te `CpuL1` ile en küçük pay ilk satırda 310, üçüncü satırda 160 µs'dir.
  - `CudaL1`'de `ran-slot` ve `l1-dl` ayrı CPU'dadır (`orin-nx.md` 6.1); bu kurallar gerekmez.

**Kaçırma davranışı.** L1 her UL sonucunu, geç de olsa, tam bir kez yazar; hiçbirini atmaz.

| Olay | L1 ve `radio-tx` | L2 |
|---|---|---|
| DL mesajı son andan sonra geldi veya hiç gelmedi | Slot L1'in durumundan yayınlanır; `ErrorIndication{DlTti, LateRequest}` (`ind_dl`) | O slotun DCI'ları ve PDSCH'leri yayınlanmadı |
| Mesaj zamanında geldi, L1 kesime yetişmedi | `radio-tx`, T(n) − 250 µs'de `tx_slot`'ta slot n'i bulamazsa sıfır slotunu gönderir ve `ind_tx`'e `ErrorIndication{DlTti, SlotMissed}` yazar. `transmit` `late` dönerse de yazar | Aynı; SSB ve TRS de yayınlanmadı |
| `tx_slot` kesimden sonra yazıldı | `radio-tx`, beklediği slottan eski elemanı okumadan çeker; örnekleri kullanılmaz, ikinci bildirim yazılmaz | — |
| `l1-dl` slota başlarken T(n) − 270 µs geçmiş | Slot kodlanmaz, `BufferRef`'ler bırakılır, `tx_slot` yazılmaz; gecikme sonraki slota taşınmaz | `SlotMissed` yukarıdaki yoldan gelir |
| `Crc` k*'dan sonra geldi | Olağan `Crc` (`tb_ok` ise `RxData`) | Tik k*'da süreç meşgul sayılır, UL slotu başka sürece verilir. Sonuç geldiği tikte kullanılır: `tb_ok` ise TB yukarı verilir, değilse yeniden iletim sonraki periyoda (u + 20) kalır. DTX veya hata sayılmaz |
| `Uci` tik u + 3'ten sonra geldi | Olağan `Uci` | Süreç gelene kadar meşguldür, geldiği tikte kullanılır. Her ek tik en çok bir süreç daha doldurur: tik u + 7'ye kadar 16 süreç yeter (hesap) |

- `SlotMissed`'in tek kaynağı `radio-tx`'tir; L1 kendi gecikmesini ayrıca bildirmez. Böylece slotun yayınlanıp yayınlanmadığına tek thread karar verir.
- `LateRequest` veya `SlotMissed` alan DL slotunun geri bildirimindeki ve o slotta verilen UL izinlerindeki `Dtx`; OLLA, AL ve bağlantı hatası sayacına yazılmaz (`ran-protocols.md` 2.3).
- L1, DL sembolü içeren her slot için slot sırasıyla en çok bir `TxSlot` yazar. Tam UL slotunda yazmaz; `radio-tx` bunu `TddPattern`'den bilir ve beklemez.

- Mesajı zamanında gelmeyen slotu L1 kendi durumundan yayınlar:

| Sinyal | Kaynak | Geç slotta |
|---|---|---|
| SSB (PSS, SSS, PBCH) | Saklanan `SsbConfig` + son geçerli MIB + slotun SFN'i | Yayınlanır |
| Periyodik CSI-RS / TRS | `ConfigRequest.periodic_csi_rs` | Yayınlanır |
| PDCCH, PDSCH, periyodik olmayan CSI-RS | Yalnızca mesajdan | Yayınlanmaz |

- Yayın akışı mesaj eksikliği nedeniyle durmaz.
- `UlTtiRequest`, slot n'in ilk UL sembolünden önce, n − 1 de UL slotuysa T(n)'den önce gelmelidir. `pusch_due` en az n + 2 olmalıdır; değilse `MsgSlotErr`.
- `l1-rx`, `phy_ul`'u iki anda denetler: her yazmada (`ran-slot` yalnızca tikte yazar; DL slotlarındaki tikler dahil) ve slot n'in **denetim anında**: ilk UL sembolü; n − 1 de işlenen bir UL slotuysa n − 1'in son sembolünden sonra, `ul_job`'ı yazılırken (T(n)'den sonradır; istek ortak plan için o anda gerekir, 5.4). n − 1, isteği alınmış tam bir UL slotuysa n'in isteği n − 1'in `ul_job`'ı yazılırken aranır. S slotundan sonra ya da n − 1 alınmadıysa n'in ilk sembolünde aranır. S slotunun sonunda istek halkadaysa ortak plana girer; yoksa aranmış sayılmaz. Her denetimde baştaki isteğe bakar. *Aranan slot*: isteği denetim anında aranmış en yeni slot.

| Baştaki istek | Davranış |
|---|---|
| Aranan slota veya daha öncesine ait (geç istek) | `ul_job`'a `Late` türüyle hemen geçirilir; sıradaki isteğe bakılır |
| Daha sonraki slota ait | `l1-rx`'te bekletilir; denetim biter |

- Slot n'in denetim anında, bu denetimden sonra bekletilen istek n'e aitse slot olağan işlenir. Değilse `ErrorIndication{UlTti, LateRequest}` hemen yazılır ve slotun PRACH, PUCCH ve PUSCH'u alınmaz.
- Tik k'de yazılan geç isteğin `NotProcessed` girdileri en geç T(k) + 970 µs'de `ind_ul`'dadır (hesap: d 150 + süren DL slotu 220 + MAC 300 + iki uyanma 2 · 150; önceki tikin işi bitmişse) ve tik k + 2'de kullanılır. Slot 9'un isteği, olağan tiki 6 yerine 12'de yazılsa bile k* = 14'e yetişir.
- Bu denetimin UL çözmeye yükü yoktur: 7D1S2U'da `phy_ul` tik 4–6 ve 14–16'da yazılır, çözme tik 9–13 ve 19–3 arasında sürer.
- **Geç istek** (`Late`) `l1-ul`'da şöyle kapatılır; hiçbir blok veya beklenti açık kalmaz:
  - `harq_release` olağan uygulanır.
  - Her `PuschPdu` için `CrcEntry{NotProcessed, tb_ok = false}`, her `PucchPdu` ve UCI'lı `PuschPdu` için tüm parçaları `NotProcessed` olan `UciEntry` yazılır.
  - `new_data = true` ise sürecin eski kaydı bırakılır (blok ve tampon; çözülüyorsa ayrılır, 6.1); `new_data = false` ise kayıt değişmez.
- **Hiç gelmeyen istek:** L1 PDU'ları bilmediğinden yalnızca `LateRequest` üretir. L2, `LateRequest` ile beklenti kapatmaz: gönderdiği her PDU'nun `Crc`/`Uci`'si en geç istek alınınca gelir, göndermediği PDU için beklentisi yoktur.
- Geçersiz PDU (`InvalidPdu`) veya biçimi bozuk istek (`MsgSlotErr`) için de aynı `NotProcessed` girdileri yazılır.

**Kontrol akışı (Config, Start, Stop).** Durum makinesinin sahibi `l1-dl`'dir. Her istek aynı tek yönlü zincirden geçer: `phy_ctl` → `l1-dl` → `l1_ctl` → `l1-rx` → `ul_job` → `l1-ul` → `l1_ack` → `l1-dl` → `ControlResponse`. Her halka SPSC olduğundan, istekten önce yazılmış tüm mesajlar zincir üzerindeki thread'lere görünür.

| İstek | `l1-dl` | `l1-rx` | `l1-ul` |
|---|---|---|---|
| Config | Denetler (1.3 ve 6.5'teki üst sınırlar dahil), tüm tabloları içeren yeni değişmez bağlamı (`CellContext`) `open`'da ayrılmış iki yerden boş olanında kurar; hata varsa zinciri başlatmadan `InvalidConfig` | Bağlam işaretçisini değiştirir | Değiştirir, onaylar; `l1-dl` eski bağlamı bırakır |
| Start | `running` bayrağını açar (6.5; tikler başlar), yayını başlatır | OFDM almaya başlar | Onaylar |
| Stop | Süren slotu bitirir, sonra yayını ve `running` bayrağını kapatır (tikler durur); `phy_dl`'yi boşaltır, her `BufferRef`'i üstlenip bırakır | Süren slotu bitirir; `phy_ul`'da kalan istekleri `Late` olarak geçirir, ardından Stop'u yazar | Aşağıdaki dört adım, sonra onay |

`l1-ul`'da Stop:
1. `ul_job`'daki işler sırayla kapatılır; `Late` istekler yukarıdaki gibi `NotProcessed` ile biter.
2. Süren çözmeler `LdpcJob.cancel` ile iptal edilir. `l1-ul` beklemez; son tamamlanma gelince devam eder.
3. Biten TB'ler olağan sonuçla, iptal edilenler `NotProcessed` ile bildirilir.
4. Tüm HARQ kayıtları bırakılır: `tb_ul` blokları havuza döner, yumuşak tamponlar boşalır. Sonra `l1_ack` yazılır.

- L2, Stop gönderdikten sonra `ControlResponse` gelene kadar `DlSlotRequest` ve `UlTtiRequest` göndermez; halkaları boşaltmayı sürdürür. `ControlResponse`'tan sonra `ind_ul` ve `ind_rx`'i bir kez daha boşaltır; o andan sonra L1 hiçbir `BufferRef` tutmaz.
- Stop'ta süren slotun örnekleri en geç T(n + 1) + 150 µs'ye kadar beklenir; gelmeyen kayıp sayılır.
- `ControlResponse{Stop}` en geç 4 slotta gelir (hesap: süren slot 0,5 ms + `l1-ul` ön ucu ≤ 0,5 ms + iptal ≤ 0,3 ms (4.1) + uyanmalar 4 · 0,15 ms = 1,9 ms < 2 ms).

- Hata kodları (`ErrorCode`). İlk dokuzunun anlamı [FAPI-S]'dendir; son dördü gStack'e özeldir:

| Kod | [FAPI-S] adı | Anlam |
|---|---|---|
| `Ok` | MSG_OK | Mesaj geçerli |
| `InvalidState` | MSG_INVALID_STATE | Mesaj bu durumda geçersiz |
| `InvalidConfig` | MSG_INVALID_CONFIG | Yapılandırma geçersiz; `ErrorIndication`'da `pdu_type = ConfigField` (6.3) |
| `SfnOutOfSync` | SFN_OUT_OF_SYNC | `DlTtiRequest`'in slotu beklenen DL slotu değil (aşağıda, kural 1) |
| `MsgSlotErr` | MSG_SLOT_ERR | `DlTtiRequest` (kural 2) / `UlTtiRequest` biçimi geçersiz; UL'de her PDU `NotProcessed` ile kapatılır |
| `BchMissing` | MSG_BCH_MISSING | SSB slotunda `SsbPdu` yok; SSB saklanan MIB ile yine yayınlanır |
| `InvalidSfn` | MSG_INVALID_SFN | `UlDciRequest` / `TxDataRequest`'in slotu mesajınkinden farklı, yok sayıldı (kural 4) |
| `UlDciErr` | MSG_UL_DCI_ERR | `UlDciRequest` biçimi geçersiz (kural 3) |
| `TxErr` | MSG_TX_ERR | `TxDataRequest` biçimi geçersiz (kural 4) |
| `LateRequest` | — | Mesaj süresinde gelmedi ya da atlandı; slot başına bir kez. Sonradan gelirse yeniden üretilmez |
| `InvalidPdu` | — | Tek PDU geçersiz (alan 2.3'teki kurallara uymuyor, TBS/BG uyuşmazlığı, SSB veya DMRS çakışması); diğer PDU'lar işlenir. UL'de PDU `NotProcessed` ile kapatılır |
| `PoolExhausted` | — | `tb_ul` havuzu boş; LLR'ler birleştirildi, PUSCH çözülmedi |
| `SlotMissed` | — | DL slotu yayın kesimine yetişmedi, sıfır gönderildi; `radio-tx` yazar |

**Hatalı `DlSlotRequest`** (karar). Aşağıdaki hatalar mesajın bir parçasınındır (`pdu_type = None`) ve parça başına en çok bir tanedir; tek PDU'nun hatası ayrıca `InvalidPdu`'dur. Her durumda bütün `BufferRef`'ler bırakılır. Hatanın `PhyIndication.slot`'u mesajın slotudur.

| # | Kod (`message`) | Koşul | Sonuç |
|---|---|---|---|
| 1 | `SfnOutOfSync` (`DlTti`) | Slot, beklenen DL slotu değil: DL sembolü yok; mesajı daha önce işlendi; henüz hiçbir tikin hedefi değil; `SlotPoint` tanımsız | Mesajın tamamı yok sayılır. Beklenen slot değişmez: kendi mesajı son ana kadar gelirse kullanılır, gelmezse slot L1'in durumundan yayınlanır ve `LateRequest` yazılır |
| 2 | `MsgSlotErr` (`DlTti`) | Bir listenin boyu sınırını aşıyor; ya da bir PDCCH, PDSCH veya CSI-RS (ZP dışında) slotun DL sembolü olmayan bir sembolünde sinyal istiyor. Böyle bir sembol `tx_active_mask`'e konamaz (6.2) | Mesajın tamamı, UL izinleri dahil, yok sayılır; slot L1'in durumundan yayınlanır. `LateRequest` yazılmaz |
| 3 | `UlDciErr` (`UlDci`) | Bir listenin boyu sınırını aşıyor ya da bir CORESET slotun DL sembollerinin dışına taşıyor. Tanımsız CORESET `InvalidPdu`'dur (6.3) | Yalnız UL izinleri yayınlanmaz |
| 4 | `InvalidSfn` (`UlDci`, `TxData`) | Parçanın `slot`'u mesajınkinden farklı | Yalnız o parça yok sayılır. `TxData`'da verisi olmayan PDSCH'ler yayınlanmaz; `TxErr` yazılmaz |
| 4 | `TxErr` (`TxData`) | Liste boyu sınırı aşıyor (hiçbir PDSCH yayınlanmaz); PDSCH'siz TB, TB'siz PDSCH, yinelenen `pdu_index`, `len` ≠ `tb_size_bytes` ya da blok dışına taşan pencere | Eşleşen PDSCH'ler yayınlanır, öbürleri yayınlanmaz |

- **Atlanan mesaj.** Halka sırayı korur: beklenenden sonraki bir slotun mesajı gelince aradaki DL slotlarının mesajı artık gelmez. Bu slotlar beklenmeden L1'in durumundan yayınlanır, her birine `LateRequest` yazılır, gelen mesaj kendi slotunda kullanılır. Mesaj `SfnOutOfSync` ile atılsaydı tek eksik mesajdan sonra gelen her mesaj da atılırdı: slot n + 2'nin mesajı (T(n + 2) − 1250 µs), slot n + 1'in son anından (T(n + 1) − (250 + B); 40 MHz'te −470, 20 MHz'te −370 µs) öncedir.
- `LateRequest` yazılmış slotun mesajı sonradan gelirse sessizce atılır; `SfnOutOfSync` sayılmaz.
- **İlk slot** (`realtime = true`). `running` açıldıktan sonra gelen ilk geçerli mesajın slotudur. Start anında havadaki slot s ise ilk tikin hedefi s + `dl_lead_slots` + 1 ya da + 2'dir; ikincisinin son anına kadar mesaj gelmezse yayın o slotla (UL ise sonraki DL slotuyla) L1'in durumundan başlar.
- Hücre RUNNING değilken gelen `DlSlotRequest` atılır: `InvalidState` (`DlTti`).
- Start anında havadaki slot alınmaz. İlk tikin hedefinden önceki UL slotları için `LateRequest` yazılır (7D1S2U'da en çok 3); MAC bunları yok sayar.
- `SsbPdu`, slotta yayınlanan bir SSB'yi göstermiyorsa `InvalidPdu`'dur (`pdu_type = Ssb`); SSB son geçerli MIB ile yayınlanır.
- **UL:** `MsgSlotErr` ve `LateRequest`'i `l1-rx` bulur ve `ind_rx`'e yazar. UL'de `MsgSlotErr`: bir listenin boyu sınırını aşıyor; PUSCH varken `pusch_due` < n + 2; `SlotPoint` tanımsız ya da slotta UL sembolü yok; slot havadaki slottan `dl_lead_slots` + 2'den daha ileride. İlk iki durumda ayrıca `LateRequest` yazılmaz.

DCI'ların birbiriyle ve SSB ile çakışması denetlenmez; L2 ayırır. `SsbEncoder::encode` MIB'i denetlemez: önce `accepts` çağrılır, `false` ise `InvalidPdu` üretilir ve son geçerli MIB sürer. SSB'nin boş RE'lerine dokunulmaz; ızgara slot başında sıfırlanır. `SsbEncoder::create` şunlara bakmaz, `Config`'te denetlenir: SSB'nin GSCN rasterı (`arfcn_to_gscn`), `dl_point_a_arfcn`, `scs_mu`, SSB slotunun DL olması, `offset_to_carrier` ≤ 2199. `SsbPdu.block_index` de `encode`'a gitmez; ayrıca denetlenir.

### 6.5 L1 arka uçları

L1'in tamamı değiştirilebilir. L2 ve `src/gnb` yalnızca bu bölümü görür; hangi arka ucun çalıştığı mesajlardan anlaşılmaz.

| Arka uç | Makine | Yapı |
|---|---|---|
| `CpuL1` | i7-1355U (AVX2); Orin NX'te yedek (NEON) | `l1-dl`, `l1-rx`, `l1-ul`, `l1-worker` (5.4); LDPC 4.1'deki arayüzden |
| `CudaL1` | Orin NX | L1'in tamamı GPU'da (`orin-nx.md`) |

Seçim `l1_backend: cpu | cuda` anahtarıyladır; istenen arka uç derlenmemişse `make_l1` hata döner ve süreç başlamaz.

```cpp
// src/phy/api/l1.h
struct L1Options {                     // açılışta sabitlenir; bellek ve planlar bu üst sınırlara göre ayrılır
  uint16_t max_ue;                     // 32
  uint8_t  max_ul_harq;                // 16
  uint16_t max_carrier_n_rb;           // 106
  uint16_t max_fft_size;               // 1536
  uint32_t max_sample_rate_hz;         // 46 080 000
  uint8_t  max_n_tx, max_n_rx;         // 1, 1 (test: 2 RX)
  bool     realtime;                   // RadioCaps::realtime; false: adımlı kip (aşağıda)
  const rt::ThreadPlan* threads;       // L1 kendi thread'lerini adıyla bulur (platform.md 4.9)
  std::string_view ldpc_backend;       // yalnız CpuL1: "avx2" | "neon"; boşsa mimariye göre (4.1)
};
struct RxChunk { SlotPoint slot; SampleTime time; uint32_t first_sample, count, lost; };   // örnekler rx_samples'ta
struct TxSlot  { SlotPoint slot; SampleTime time; uint16_t tx_active_mask; };              // örnekler tx_samples'ta; sembol maskesi
struct L1Ports {                       // src/gnb kurar; L1 sahibi değildir
  SpscRing<PhyControlRequest, 4>& phy_ctl;
  SpscRing<DlSlotRequest, 8>&     phy_dl;
  SpscRing<UlTtiRequest, 8>&      phy_ul;
  SpscRing<PhyIndication, 64>&    ind_rx;
  SpscRing<PhyIndication, 512>&   ind_ul;
  SpscRing<PhyIndication, 64>&    ind_dl;
  SpscRing<RxChunk, 128>&         rx_chunk;      // radio-rx → L1
  SpscRing<TxSlot, 8>&            tx_slot;       // L1 → radio-tx
  std::span<cs16>   rx_samples, tx_samples;      // slot halkaları; bir slotun yeri: mutlak slot mod halka boyu. Yazan, her slottan önce halkasının (rx_chunk, tx_slot) free_slots()'unu çağırır; tx_slot'un elemanı örnekleri okunduktan sonra çekilir
  BufferPool&       tb_dl;                       // L1 yalnız okur; sahibi ran-slot
  BufferPool&       tb_ul;                       // sahibi L1'in ind_ul'a yazan thread'i
  const SlotClock&  clock;
  Notifier&         ran_slot;                    // Control yazılınca
  Notifier&         radio_tx;                    // tx_slot yazılınca
  std::atomic<bool>& running;                    // yalnızca L1 yazar; açıkken src/gnb tik üretir
};
class L1 {
 public:
  virtual ~L1() = default;
  [[nodiscard]] virtual Result<void> open(const L1Ports&) = 0;   // açılışta bir kez; RT değil
  virtual void close() noexcept = 0;                             // Stop'tan sonra
  virtual Notifier& dl_notifier() noexcept = 0;                  // phy_ctl, phy_dl yazan uyandırır
  virtual Notifier& ul_notifier() noexcept = 0;                  // phy_ul, rx_chunk yazan uyandırır
  virtual void step(SlotPoint dl_due) noexcept = 0;              // yalnız adımlı kip (aşağıda); biriken işin tamamını bitirir
  [[nodiscard]] virtual uint32_t dl_budget_us() const noexcept = 0;   // B ≤ arka ucun üst sınırı (6.4); Config'ten sonra geçerli
};
Result<std::unique_ptr<L1>> make_l1(std::string_view backend, const L1Options&);   // "cpu" | "cuda"
```

**Açılış sırası** (`src/gnb`):
1. `make_l1(l1_backend, seçenekler)`.
2. Örnek halkaları, `tb_dl` ve `tb_ul` için bellek bölgeleri (`MappedRegion`, `platform.md` 4.1): sayfa hizalı, boyu sayfanın katı. Sahibi `src/gnb`'dir. Havuzlar bölgenin aralığı üzerinde kurulur (`BufferPool::create(…, memory)`); `BufferPool::memory()` aynı aralığı verir.
3. `open(ports)`: L1 kendi belleğini, tabloları, FFT planlarını ve thread'leri kurar; dört bölgeyi aygıtına tanıtır; `CpuL1` maliyet modelini ölçer (5.4; adımlı kipte ölçmez). Hata dönerse süreç başlamaz.
4. `Config`, `Start` … `Stop`.
5. `close()`: aygıtta süren tüm işleri bekler, thread'leri bitirir, tanıtımları kaldırır. Bölgeler `open` ile `close` arasında taşınmaz ve bırakılmaz.

**Üst sınırlar.** `open`'dan sonra L1 bellek ayırmaz. Boyutlar (hesap; parantezde 32 UE, 106 PRB, 1 RX):

| Yapı | Boy |
|---|---|
| Yumuşak tamponlar | (`max_ul_harq` · `max_ue` + 16) · C_max · 25344 bayt (528 · 14 · 25344 = 187 MB). C_max: `max_carrier_n_rb`'de 256QAM'in en büyük TB'sinin CB sayısı (106 PRB: 14; 51 PRB: 7). C_max, veri taşımayan en az iki DMRS sembolü varsayar. Daha çok CB isteyen PUSCH (ör. pos0, MCS 27: 15 / 8 CB) `InvalidPdu`'dur |
| UL ızgaraları | `kUlGrids` · `max_n_rx` · 14 · 12·`max_carrier_n_rb` · 8 bayt (0,57 MB) |
| FFT planları | `max_fft_size`'a kadar desteklenen her boy (768, 1024, 1536; 1.2) |
| `LdpcJob`, `UlSlotJob` | `kMaxLdpcJobs` 32, `ul_job` derinliği 8 |

`ConfigRequest` bir üst sınırı aşarsa reddedilir: `ControlResponse{Config, InvalidConfig}`; önceki yapılandırma değişmez. Denetlenen çiftler: `max_ue` ↔ `max_ue`; `ul_harq_processes` ↔ `max_ul_harq`; `carrier_n_rb` ↔ `max_carrier_n_rb`; `fft_size` ↔ `max_fft_size`; `sample_rate_hz` ↔ `max_sample_rate_hz`; `n_tx`, `n_rx` ↔ `max_n_tx`, `max_n_rx`. Daha küçük değer kabul edilir: 40 MHz için açılmış L1, 20 MHz hücreyi yeniden açılmadan çalıştırır.

- `n_rx` > 1'de `rx_samples`'ta bir slotun yeri `n_rx` slot boyudur ve antenler slot içinde art arda durur; `RxChunk.first_sample` ve `count` her antende aynı aralığı gösterir.
- `open`, havuzların blok sayısına bakmaz: testler tek bloklu `tb_ul` kullanır. Havuzun yeterliği L2 yapılandırmasının işidir (6.1).

Slot yolunda sanal çağrı yoktur: üreticiler iki `Notifier`'ı `open`'dan sonra bir kez alır. (`step` slot başına bir sanal çağrıdır, ama yalnız adımlı kiptedir.)

**Adımlı kip** (`L1Options.realtime = false`; `platform.md` 3.3). Sonuç makine hızına bağlı olamaz; üç kaynağı kaldırılır: duvar saatine bağlı son anlar, sonuçların halkaya ne zaman düştüğü ve ölçümle seçilen FFT planı.

| Konu | Kural |
|---|---|
| Halkalar | L1, `L1Ports` halkalarını **yalnız `step` içinde** okur ve yazar; `Notifier`'ların uyandırması iş başlatmaz |
| `step(dl_due)` döndüğünde | Çağrıdan önce halkalara yazılmış her şey işlenmiş ve sonuçları halkalardadır: `dl_due` dahil her DL slotunun `TxSlot`'u, `rx_chunk`'taki UL slotlarının tüm `Rach`, `Uci`, `Crc`, `RxData` ve `Error`'ları, kontrol isteğinin `ControlResponse`'u (istisnası "Stop" satırında). L1 sonraki `step`'e kadar boştur |
| Adım başına UL | En çok 4 UL/S slotu (`CpuL1`'de 4 ızgara, 6.1; `CudaL1`'de 4 GPU örneği, `orin-nx.md` 4.5). Aşılırsa sonuç makine hızına bağlı olur |
| Stop | Saat `step` içinde durduğundan, çözme sürerken gelen Stop'ta `ControlResponse{Stop}` sonraki bir `step`'e kalabilir; sürücü bunu bekler: yanıt gelene kadar saati ilerletip `step` çağırır |
| DL'nin son anı | `step` çağrısının kendisidir. `dl_due`'ya kadar mesajı gelmemiş DL slotları, sırayla, 6.4'teki gibi L1'in durumundan kurulur ve `LateRequest` yazılır; sonradan gelen mesajları işlenmez. `Notifier::wait_until` ve "T(n) − 270 µs geçmiş" denetimi kullanılmaz; L1 hiçbir slotu gecikmeden dolayı atlamaz |
| UL | Geç istek denetimi (6.4) slot sırasına dayandığından aynen geçerlidir |
| Süre | L1 süre ölçmez, zamanı yalnız `L1Ports.clock`'tan okur ve o, `step` sırasında ilerlemez. İş zaman almaz: işçi havuzu işçisizdir (`platform.md` 4.3), ortak plan her TB'yi kabul eder, yineleme sınırı `ldpc_max_iterations`'tır. `deadline_hit` yalnız çağıran saati `pusch_due`'nun sınırından ileri aldıysa oluşur. Tek istisna, `HostRuntime`'a testin verdiği süre tablosudur (`orin-nx.md` 7.3): sanal bitişi `clock.now_ns()`'ten sonra olan işi `step` beklemez, sonucunu saat oraya geldikten sonraki `step` yazar |
| FFT planı | `realtime = false` iken `FftPlanning::Estimated`, true iken `Measured` seçilir |
| İlk slot | Start'ı işleyen `step`'in `dl_due`'sundan sonraki ilk DL slotudur |
| Çağıran | Tek thread (`src/gnb`'nin adımlı sürücüsü veya test). Çağrı sürerken halkalara kimse yazmaz, `ind_*`'yi kimse okumaz (`tx_slot` okunabilir). `rx_chunk` yalnız tam slotlar taşır. `dl_due` geri gitmez. `realtime = true` iken çağrılması tasarım hatasıdır (`fatal`) |
| Belirlenimcilik | Aynı girdi ve aynı `step` dizisi, halka içi sıra dahil aynı çıktıyı verir. İki arka ucun aynı sırayı vermesi istenmez |

`step` içindeki sıra, `CpuL1`'de `Step` elemanının kontrol zinciriyle (6.4) aynı yoldan geçmesiyle sağlanır:
1. Çağıran `dl_due`'yu `l1_step`'e yazar ve bekler.
2. `l1-dl`: `phy_dl`'deki mesajlar ve `dl_due`'ya kadar eksik slotlar, sonra `phy_ctl`. Böylece Stop'tan önce yazılmış DL mesajları yayınlanır. Ardından `l1_ctl` ← Step.
3. `l1-rx`: `l1_ctl`'den aldığı her elemandan önce `rx_chunk` ve `phy_ul`'u boşaltır. `ul_job` ← Step.
4. `l1-ul`: `ul_job`'ları ve süren çözmeleri bitirir. `l1_ack` ← Step.
5. `l1-dl`: kontrol isteği varsa `ControlResponse`'u yazar (adımın son elemanıdır), çağıranı uyandırır.

**Ortak sözleşme:**

| Konu | Kural |
|---|---|
| Mesajlar | 6.2–6.4 aynen: tam bir `Crc`/`Uci`, `NotProcessed`, `deadline_hit`, `LateRequest`, `harq_release`, Stop |
| Halka uçları | Her halkanın L1 tarafındaki ucunu tek thread tutar |
| Sınırdan geçen veri | Yalnızca mesajlar, `rx_samples`, `tx_samples` ve TB blokları. Hepsi CPU'dan okunur ve yazılır. L1 bu bölgeleri `open`'da kendi aygıtına tanıtır; tanıtamazsa `open` hata döner, kopyalı ikinci yol yoktur |
| L1'in içi | Izgara, kanal kestirimi, LLR ve yumuşak tampon. Yeri, düzeni ve ömrü arayüzde görünmez; hiçbir mesaj bunlara işaretçi taşımaz |
| Görünürlük | `RxData` yazıldığında TB bloku, `tx_slot` yazıldığında slotun örnekleri CPU'da tamdır; aygıttaki iş bitmiş ve bellek eşitlenmiştir |
| Adımlı kip | Yukarıdaki `step` sözleşmesi |
| Süre (`realtime = true`) | DL: son mesajdan `tx_slot`'a, uyanma dahil, ≤ `dl_budget_us()`; üst sınırı `CpuL1`'de 220, `CudaL1`'de 280 µs (6.4); UCI hedef u + 2, kesin u + 3; PRACH u + 2; PUSCH `pusch_due`; Stop ≤ 4 slot |
| Zaman | `SampleTime`, `SlotPoint` ve `SlotClock` (`src/common/time`); L1 kendi saatini tutmaz |

---

`l1-rx`, örnek halkasının boyu kadar (20 slot) geride kaldığı slotu kayıp sayar: yeri yeniden yazılmıştır ve `c_init` aynı olduğundan yanlış slotun TB'si doğru sanılabilirdi. Denetim okumadan önce ve sonra yapılır.

## 7. Modüller

```
/src/phy
  api/          L1–L2 mesaj türleri ve l1.h (Bölüm 6)
  common/       kaynak ızgarası (resource_grid.h), L1 sabitleri (limits.h: kMaxCb, kMaxLdpcJobs, kMaxPlanTb, kMaxCarrierRb), CbCrc (cb_crc.h),
                LLR ölçeği (llr.h: kLlrScale), yeni TB'nin boyu (tb_size.h; DL ve UL ortak, 2.3; L2 kendi hesabını ayrıca yapar),
                1.3'ün bağıntıları ve üç koşulu (frequency.h; L2 kendi hesabını ayrıca yapar)
  sequences/    Gold, DMRS ve CSI-RS c_init, PSS/SSS, düşük PAPR, PUCCH atlaması, Zadoff-Chu, PRACH öndizileri
    tables/     kısa düşük PAPR dizilerinin φ tabloları (üretilmiş)
  crc/          CRC
  ldpc/         kodlayıcı, bölütleme, rate matching, row_set.h, ul_plan.h, decoder.h (4.1)
    tables/     BG1 ve BG2 kaydırma tabloları (üretilmiş)
    cpu/        CPU çözücü arka ucu: skaler, AVX2 ve NEON çekirdekleri
  polar/        kodlayıcı, SCL çözücü, rate matching, kısa blok kod
    tables/     güvenilirlik dizisi, serpiştirme desenleri (üretilmiş)
  modulation/   eşleyici, LLR demodülatör
  ofdm/         FFTW sarmalayıcı, modülatör, demodülatör, faz telafisi
  downlink/     ssb, pdcch, pdsch, csi_rs
  uplink/       channel_estimator, equalizer, pusch, pucch_receiver, pucch_sequences (F0/F1), pucch_format2, pucch_channel, pucch_tables, pucch_kernels, prach, harq_buffer
  processor/    CpuL1: L1 içi halkalar (queues.h), thread gövdeleri, DL/UL iş grafiği, arayüz uyarlayıcı
  cuda/         CudaL1 (orin-nx.md 4.12)
  l1_factory.cpp  make_l1
/tests/phy, /tests/vectors, /tests/reference, /tests/bench
```

| Modül | Bağımlılık |
|---|---|
| api, common | `src/common` |
| sequences, crc, modulation, ofdm | common |
| ldpc | common, crc |
| polar | common, crc |
| downlink | sequences, crc, ldpc, polar, modulation, common, api |
| uplink | sequences, crc, ldpc, polar, modulation, ofdm, common, api |
| processor | downlink, uplink, ofdm, ldpc, common, api |
| cuda | common, api, `ldpc/segmentation.h`, `ldpc/rate_match.h` (N_cb, k0, E_r ve satır kümesi CPU'da hesaplanır), `ldpc/row_set.h`, `ldpc/ul_plan.h`; yalnız tabloları: ldpc, polar (güvenilirlik dizisi, serpiştirme), sequences, crc |

Kurallar:
- Bu tablonun makinece okunan hali `src/phy/CMakeLists.txt`'teki `GSTACK_PHY_DEPS_*` ve `GSTACK_PHY_HIDDEN_*` listeleridir; `#include` yönünü CMake yapılandırırken ve `scripts/dev/check_arch.py` denetler.
- **Bağımlılık yönü:** `src/phy` yalnızca `src/common`'a bağlıdır; `src/radio`, `src/ran` ve `src/gnb`'yi tanımaz. `radio-rx` ve `radio-tx` gövdeleri, tik üretimi ve `L1Ports`'un kurulması `src/gnb`'dedir. `SampleTime`, `SlotPoint` ve `SlotClock` `src/common/time`'dadır.
- `processor` ve `cuda` dışındaki modüller iş parçacığını bilmez. `processor`, platformun verdiği `Executor` arayüzüne iş gönderir (tanımı platform.md); `ldpc/cpu`, kendisine verilen `WorkerPool`'a. `uplink` çözücünün yalnızca `decoder.h`'sini görür.
- `ldpc`, `api`'ye bağlanmaz: ortak sınırlar `phy/common/limits.h`'dedir.
- **Tablolar:** üretilmiş olanlar `ldpc/tables/`, `polar/tables/` ve `sequences/tables/` altındadır; elle değiştirilmez, üreten betik depodadır (`platform.md` 8.1). `crc` sabitleri ve Gold atlama tabloları `constexpr` olarak kendi başlıklarında hesaplanır. Hepsi düz dizidir, mimariye özgü kod içermez; `cuda` da aynı başlıkları kullanır.
- Örnek sınırı `L1Ports`'tadır (6.5): `cs16` slot halkaları, zaman damgası, `tx_active` maskesi, kayıp örnek sayısı.
- `cs16`, `cf32`, hizalı bellek, `BufferPtr`/`BufferRef`, `StaticVector`, halkalar ve CPU özellik denetimi `src/common`'dadır (`platform.md` 4); L1 kendi kopyasını tanımlamaz.
- Intrinsics ve vektör türleri yalnızca aşağıdaki çekirdek dosyalarındadır; CUDA kodu yalnızca `cuda/` altındadır. Taban bayrakları, ek uzantı sonekleri ve denetim `platform.md` 5 ve 5.1'dedir.
- Çekirdek imzaları düz türler taşır; vektör genişliği arayüze ve ortak veri yapılarına girmez.
- Her çekirdeğin skaler ve x86-64 eşi vardır. NEON eşi, GPU'suz 20 MHz yedeğinin gerektirdiği beş çekirdekte yazılır (`orin-nx.md` 5); kalanlarda aarch64 skaler eşi kullanır ve aygıtta süre tutmazsa NEON eşi eklenir. Tablo açılışta `simd::cpu()` ile seçilir ve hepsi aynı testten geçer.
- Slot yolunda bellek ayırma, kilit, sistem çağrısı ve günlük biçimlendirme yoktur.

Çekirdek dosyaları:

| Dizin | Skaler | x86-64 | aarch64 | İş |
|---|---|---|---|---|
| `crc/` | `crc_scalar.cpp` | `crc_vpclmul.cpp` | `crc_armce.cpp` (PMULL) | CRC katlama |
| `ldpc/cpu/` | `ldpc_dec_scalar.cpp` | `ldpc_dec_avx2.cpp`; isteğe bağlı `ldpc_dec_vnni.cpp` | `ldpc_dec_neon.cpp` | LDPC çözme |
| `ldpc/` | `rate_match_scalar.cpp` | `rate_match_avx2.cpp` | `rate_match_neon.cpp` | Bit serpiştirme, ters RM, HARQ toplama |
| `polar/` | `polar_scl_scalar.cpp` | `polar_scl_avx2.cpp` | skaler | SCL çözme |
| `polar/` | `short_block_scalar.cpp` | `short_block_avx2.cpp` | skaler | Hadamard dönüşümü |
| `modulation/` | `mapper_scalar.cpp` | `mapper_avx2.cpp` | skaler | Eşleme |
| `modulation/` | `demapper_scalar.cpp` | `demapper_avx2.cpp` | `demapper_neon.cpp` | LLR, ters karıştırma |
| `ofdm/` | `ofdm_scalar.cpp` | `ofdm_avx2.cpp` | `ofdm_neon.cpp` | Faz telafisi, `cf32` ↔ `cs16` |
| `uplink/` | `channel_est_scalar.cpp` | `channel_est_avx2.cpp` | skaler | LS kestirim, süzme, ara değerleme |
| `uplink/` | `equalizer_scalar.cpp` | `equalizer_avx2.cpp` | skaler | MRC/MMSE |
| `uplink/` | `pucch_scalar.cpp` | `pucch_avx2.cpp` | skaler | Dizi korelasyonu, F2 DMRS ve eşitleme |
| `uplink/` | `prach_scalar.cpp` | `prach_avx2.cpp` | skaler | Kök çarpımı, güç profili |

Gold dizisi ile 64 bitlik sözcüklerle çalışan LDPC ve Polar kodlayıcı taşınabilir C++'tır; çekirdek dosyası yoktur. FFT, FFTW'dedir.

Paralel geliştirme sırası:

| Aşama | Paralel işler | Ön koşul |
|---|---|---|
| 0 | api + common (tek iş) | `src/common` türleri ve tamponu |
| 1 | sequences; crc; modulation; ofdm; `/tests/reference` | 0 |
| 2 | ldpc kodlayıcı + rate matching; `decoder.h` + `ldpc/cpu`; polar + kısa blok | crc |
| 3 | ssb + pdcch; pdsch + csi_rs; kanal kestirimi + pusch; pucch; prach | 1 ve ilgili 2 |
| 4 | processor (`CpuL1`); cuda (`CudaL1`) | 3; cuda için api, tablolar ve ortak testler |
| Her aşama | Listedeki aarch64 çekirdekleri | Skaler eşi ve testi |

Aynı aşamadaki işler ayrı dizinlere yazar.

---

## 8. Doğrulama

### 8.1 Bağımsız referanslar

| Referans | Ne sağlar | Durum |
|---|---|---|
| 3GPP FRC tabloları, [104] Ek A | TBS, CB sayısı, CB boyu, kodlanmış bit sayısı | Resmî; ücretsiz |
| NR-FR1-TM, [141] 4.9.2 | Tam belirlenmiş DL içeriği: PN23 veri, N_ID_cell = 1, 7D1S2U | Resmî tanım; hazır örnek dosyası bulunamadı |
| Sionna testleri [SIO] | `test/codes/ldpc/k*_n*_G.npy`, `test/codes/polar/E*_k*_K*_{u,c}.npy`, `test/unit/nr/tb_refs/*.npz`, `reference_dmrs_*.npy`, `pusch_test_configs/` | Depoda var; makinede kurulu değil |
| OAI nrUE [OAI-U], [OAI-Z] | SA kayıt ve PDU oturumu, FR1 30 kHz; n78, 106 PRB ZMQ örneği. Bağlantı: `ChannelHub`'ın ZMQ köprüsü (`src/radio/zmq/`; `ran-protocols.md` 13.3, 13.4) | Belgede var; makinede kurulu değil |
| OAI fiziksel simülatörleri [OAI-P] | `nr_dlsim`, `nr_ulsim`, `nr_pucchsim`, `nr_pbchsim`, `nr_prachsim`, `ldpctest`, `polartest`, `smallblocktest` | Belgede var; davranış karşılaştırması |
| MathWorks 5G Toolbox [MLB] | NR-TM ve FRC dalga biçimi üretimi | Ücretli lisans; kurulu değil |
| Ticari 5G SA telefon | Tüm DL çözme ve UL üretme | Mevcut |

3GPP'nin L1 için resmî bit düzeyinde test vektörü bulunamadı.

### 8.2 Blok bazında kanıt

| Blok | Dış referans | Kabul |
|---|---|---|
| CRC, bölütleme, LDPC kodlama, RM, karıştırma, modülasyon | Sionna `tb_refs`, LDPC üreteç matrisleri | Bit düzeyinde eşitlik |
| TBS | [104] Ek A FRC tabloları | Tüm FR1 CP-OFDM FRC'lerinde eşitlik |
| Polar kodlama | Sionna polar vektörleri; OAI `polartest` | Bit düzeyinde eşitlik |
| DMRS (PDSCH/PUSCH) | Sionna `reference_dmrs_*` | Karmaşık değer farkı < 1e-5 |
| PSS, SSS, PBCH, SIB1 PDCCH | OAI nrUE eşzamanlama ve MIB/SIB1 çözme; telefon | MIB ve SIB1 alanları yayınlananla aynı |
| PDCCH, PDSCH, CSI-RS | OAI nrUE; NR-TM (MathWorks varsa örnek düzeyinde) | nrUE'de CRC hatası yok (gürültüsüz) |
| OFDM, faz telafisi | OAI nrUE; NR-TM üzerinde EVM | [104] Tablo 6.5.2.2-1 |
| LLR üretimi | Testte tam log-MAP + toplam-çarpım çözücü, 8 yineleme | BLER = 10⁻²'de kayıp: 16QAM R ≈ 0,33 ve 64QAM R ≈ 0,43'te ≤ 0,15 dB, öbürlerinde ≤ 0,1 dB |
| LDPC çözme | Sionna kod sözcükleri + AWGN; `/tests/reference` BP | BLER = 10⁻²'de, aynı yineleme sayısındaki BP'ye kayıp ≤ 0,3 dB; altı kodun her biri ayrı (aşağıda, "LDPC kaybı") |
| Polar çözme | `/tests/reference` SC eğrileri | BLER = 10⁻²'de SC'ye kazanç, kayan noktalı SCL L = 8'inkinin en çok 0,2 dB altında; altı kodun her biri ayrı (aşağıda, "SCL kazancı") |
| PUSCH kanal kestirimi ve eşitleme | Aynı slotları kanalı bilerek alan alıcı | Kanalı bilen alıcıya kayıp (LLR'lerin karşılıklı bilgisi): ≥ 20 PRB'de AWGN ve TDLA30 ≤ 0,15 dB (−3…0 dB'de ≤ 0,25; 30 dB'de TDLA30 ≤ 0,25), TDLB100-400 (SNR ≤ 10 dB) ve TDLC300-100 (SNR ≤ 20 dB) ≤ 0,45; 1–19 PRB ≤ 0,8; istisnalar (ölçülene göre): QPSK −4 dB'de 1 PRB ≤ 1,3 ve 2 PRB ≤ 0,9; TDLB100-400 64QAM'de 1–4 PRB ≤ 1,4; TDLC300'de SNR ≥ 18 dB'de 1 PRB ≤ 2,5, 2 PRB ≤ 1,8, 3–4 PRB ≤ 1,0. QPSK, −4 dB'de ±1 µs'nin eklediği kayıp ≥ 10 PRB'de ≤ 0,1, 4–9 PRB'de ≤ 0,2, 1–3 PRB'de ≤ 0,25 dB; 10 dB ve üstünde ≤ 0,05 dB (ölçülen değerler 3.3'te, "Gecikmelerin ortası") |
| PUSCH alma | Sionna PUSCH vericisi; OAI nrUE | 8.4 |
| PUCCH F0, F2 | OAI nrUE | 8.4 |
| PUCCH F1 | Telefon; OAI `nr_pucchsim` | 8.4 |
| PRACH | OAI nrUE (A2); telefon (A2, B4) | 8.4 |
| SIMD çekirdekler (x86-64, aarch64) | Skaler eşi; tüm Z_c ve Q_m değerleri, rastgele girdi ve aynı `/tests/vectors` verisi | Tam sayıda bit bit eşitlik; kayan noktada testte yazılı hata sınırı |
| LDPC arka uçları (AVX2, NEON) ve L1 arka uçları (`CpuL1`, `CudaL1`) | Aşağıdaki ortak testler | Hepsi için aynı ölçüt |

**Arka uçların ortak testleri.** Her düzeyde tek test programı vardır; tüm arka uçları aynı `/tests/vectors` dosyalarıyla ve aynı ölçütle sınar.

| Düzey | Girdi | Kabul |
|---|---|---|
| `LdpcDecoder` (4.1) | Gürültüsüz LLR; iki BG, tüm Z_c, dört RV birleşimi, dolgu bitli ve LBRM'li | Tüm CB'ler `Ok`, bitler gönderilenle aynı |
| `LdpcDecoder` | Sabit tohumlu AWGN | `Ok` olan her CB'nin bitleri gönderilenle aynı; BLER = 10⁻²'deki SNR "LDPC kaybı" sınırında |
| `LdpcDecoder` | Dört RV birleşimi; etkin satır kümesiyle ve tüm satırlarla | Bitler, CRC sonucu ve yineleme sayısı aynı |
| `plan_ul`, `raise_ul` (4.1) | Rastgele yük, iki slot, slot başına 1–8 TB; CPU ve GPU süre ölçütü; (4…8)² taraması | İki slot 4 yinelemeyle sığıyorsa bütün TB'ler kabul edilir; en düşük sınır taramanınkinden küçük olan durum ≤ %0,1; plan her zaman sığar; `raise_ul` sınırı düşürmez |
| `LdpcDecoder` | 4.1 sözleşmesi, kural 1–8 | Tek tamamlanma; süre sınırı; sürerken yükseltilen sınır; iptal ≤ 300 µs; `submit` `false`; kısmi grup; `on_done`'dan sonra belleğe erişim yok |
| `L1` (6.5), DL | `DlSlotRequest` dizileri | `tx_samples`, referans dalga biçiminden aynı hata sınırında; bitler çözülünce eşit |
| `L1`, UL | `rx_samples` + `UlTtiRequest` | 8.4 sınırları; doğru çözülen TB ve UCI bitleri gönderilenle aynı |
| `L1`, sözleşme | Geç, eksik, geçersiz istek; `harq_release`; Stop; süre sınırı; `L1Options`'ı aşan Config | 6.1 ve 6.4 tabloları; her PDU'ya tam bir sonuç, hiçbir blok açık kalmaz |

**LDPC kaybı** (karar). Kayıp = BLER 10⁻²'de çözücümüzün SNR'si − BP referansının SNR'si. İkisi aynı sayıda yineleme yapar: bizim 8 yinelememiz BP'nin 8 yinelemesiyle karşılaştırılır. BP eğrileri `tests/vectors/decoders/ldpc_bler.vec`'tedir (AWGN, QPSK). Sınır, altı kodun her birinde ayrı ayrı ≤ 0,3 dB'dir; ortalama alınmaz.

| Kod (`ldpc_bler.vec`) | BG, Z_c | K' / E | R | Sabit ofsetin kaybı (ön ölçüm) | Çözücünün kaybı (`phy_ldpc_loss_test`) |
|---|---|---|---|---|---|
| `a9_4_rate_0p93` | 1, 384 | 8448 / 9128 | 0,93 | 0,07 dB | 0,07 dB |
| `a4_12` | 1, 320 | 6352 / 9792 | 0,65 | 0,15 dB | −0,02 dB |
| `a1_5` | 1, 208 | 4376 / 14688 | 0,30 | 0,25 dB | 0,04 dB |
| `tbs984_rate_0p46` | 2, 104 | 1000 / 2200 | 0,45 | 0,19 dB | 0,06 dB |
| `tbs96_rate_0p21` | 2, 20 | 112 / 528 | 0,21 | 0,27 dB | 0,11 dB |
| `a3_12` | 2, 288 | 2808 / 14688 | 0,19 | **0,42 dB** | 0,12 dB |

- Ön ölçüm: T3 denetiminin Python denemesi (betik depoda değil); `int8` katmanlı ofset min-sum, LLR ölçeği 4, β = 2 (0,5 LLR), 8 yineleme, SNR başına Z_c ≥ 200'de 400, altında 3000 blok. β = 1 altı kodun hepsinde daha kötüdür (0,13–0,52 dB).
- `a3_12` istisnası gerekmedi: altı kodun hepsinde sınır 0,3 dB'dir.

`L1` satırları adımlı kipte koşar (6.5): test halkaları doldurur, `step` çağırır, çıktıyı okur. Geç DL mesajı `step`'ten sonra yazılan mesajdır; süre sınırı, saat `step`'ten önce ileri alınarak sınanır.

**SCL kazancı** (karar). Kazanç = BLER 10⁻²'de SC referansının SNR'si − çözücümüzün SNR'si. SC eğrileri `tests/vectors/decoders/polar_bler.vec`'tedir (AWGN, QPSK, E_s/N_0). Sınır, her kod için ön ölçümün 0,2 dB altıdır; ortalama alınmaz. 10⁻² noktaları log BLER'de doğrusal ara değerdir.

| Kod (`polar_bler.vec`) | K / E | N | SC, dB | SCL L = 8 ön ölçümü, dB | Kazanç, dB | En az kazanç, dB |
|---|---|---|---|---|---|---|
| `a12_e64` | 18 / 64 | 64 | 0,98 | −1,09 | 2,07 | 1,87 |
| `a19_e128` | 25 / 128 | 128 | −0,91 | −2,91 | 2,00 | 1,80 |
| `a22_e288` | 33 / 288 | 256 | −3,48 | −5,35 | 1,88 | 1,68 |
| `a40_e160` | 51 / 160 | 256 | 1,63 | −0,38 | 2,02 | 1,82 |
| `a100_e512` | 111 / 512 | 512 | −1,06 | −2,60 | 1,53 | 1,33 |
| `a300_e1000` | 311 / 1000 | 1024 | 0,16 | −0,94 | 1,10 | 0,90 |

- Ön ölçüm: kayan noktalı min-sum SCL, L = 8, CRC yardımlı, sıfır kod sözcüğü (program depoda değil); nokta başına en çok 40 000 blok, 300 hatada durur.

`CudaL1` LDPC düzeyinde değil `L1` satırlarıyla sınanır; GPU çekirdeklerinin bit eşitliği `orin-nx.md` 7.3'tedir. Çözülemeyen CB'lerin bitleri ve yineleme sayıları arka uçlar arasında karşılaştırılmaz.

Kendi vericimizle kendi alıcımızın karşılıklı çalışması yalnızca gerileme testi sayılır; uygunluk kanıtı değildir.

Test düzeyleri: birim → vektör → kanal benzetimi (8.4) → ZMQ köprüsüyle OAI nrUE (önce 20, sonra 40 MHz; `ran-protocols.md` 13.4) → kablolu (zayıflatıcılı) SDR → telefon.

### 8.3 Verici gereksinimleri

| Gereksinim | Değer | Kaynak |
|---|---|---|
| EVM | %17,5 / 12,5 / 8 / 3,5 (QPSK / 16 / 64 / 256QAM) | [104] Tablo 6.5.2.2-1 |
| Frekans hatası | ±0,1 ppm (orta menzil, yerel alan) | [104] Tablo 6.5.1.2-1 |
| Test dalga biçimleri | NR-FR1-TM1.1, 2, 2a, 3.1, 3.1a, 3.2, 3.3 | [141] 4.9.2.2 |

Pencereleme yok: sayısal ACLR 42,5 / 41 dB (20 / 40 MHz), yerel alanın mutlak sınırına dayanılır ([104] 6.6.3.3); çıkış ≈ 19 dBm'i aşarsa (dış yükselteç) 8 örneklik WOLA gerekir (hesap: 56 / 50 dB).

### 8.4 Alıcı gereksinimleri

[104] Bölüm 8, 1 RX için sınır vermez; en küçük alıcı sayısı 2'dir. Bu yüzden tüm alıcı zinciri `n_rx` ile parametriktir ve uygunluk, benzetimde `n_rx = 2` ile kanıtlanır. Kanal modelleri [104] Ek G.2 (TDLA30, TDLB100, TDLC300; düşük korelasyon). Test deseni 7D1S2U, 6:4:4.

Benzetimde iki alıcı anten, aynı göndericiyi dinleyen iki `ChannelHub` ucudur (`platform.md` 3.2). Her bağlantı bağımsız söner; bu, düşük korelasyondur ([104] Tablo G.2.3.1.2-1: α = β = 0). UL ve DL ayrı bağlantılardır ve onlar da bağımsız söner: TDD kanal karşılıklılığı modellenmez. Her yol 32 dalganın toplamıdır; zaman ilintisinin J₀(2πf_Dτ)'ya uyumu 3 Doppler periyoduna kadar sınanır (`radio_fading_statistics_test`). 6–12 periyot arasında topluluk ilintisi 0,31'e çıkar, J₀ en çok 0,13'tür (hesap).

PUSCH: tip A, 14 sembol, DMRS tip 1, pos1, 2 CDM grubu verisiz, en çok 4 HARQ iletimi, RV 0, 2, 3, 1; veri hızı ≥ %70 ([104] 8.2.1, [141] 8.2.1.5):

| Bant | Kanal | FRC | [104] SNR (dB) | [141] SNR (dB) |
|---|---|---|---|---|
| 20 MHz | TDLB100-400 | G-FR1-A3-12 | −2,9 | −2,3 |
| 20 MHz | TDLC300-100 | G-FR1-A4-12 | 10,2 | 10,8 |
| 20 MHz | TDLA30-10 | G-FR1-A5-12 | 12,5 | 13,1 |
| 40 MHz | TDLB100-400 | G-FR1-A3-13 | −2,5 | −1,9 |
| 40 MHz | TDLC300-100 | G-FR1-A4-13 | 10,0 | 10,6 |
| 40 MHz | TDLA30-10 | G-FR1-A5-13 | 12,4 | 13,0 |
| 40 MHz | TDLA30-10, 256QAM | G-FR1-A9-4 ([141]'de G-FR1-A8-4) | 19,9 | 20,5 |

PUCCH: TDLC300-100, 2 RX, 30 kHz; [104] / [141] SNR (dB):

| Test | Ölçüt | 20 MHz | 40 MHz |
|---|---|---|---|
| F0, 1 sembol | ACK kaçırma ≤ %1, DTX→ACK ≤ %1 | 9,8 / 10,4 | 9,5 / 10,1 |
| F0, 2 sembol | aynı | 3,6 / 4,2 | 3,8 / 4,4 |
| F1 | NACK→ACK ≤ %0,1 | −3,3 / −2,7 | −3,9 / −3,3 |
| F1 | ACK kaçırma ≤ %1 | −4,4 / −3,8 | −4,4 / −3,8 |
| F2, 4 bit | ACK kaçırma ≤ %1 | 5,6 / 6,2 | 5,5 / 6,1 |
| F2, 22 bit | UCI BLER ≤ %1 | 1,1 / 1,7 | 0,4 / 1,0 |

PUCCH, 1 RX, aynı kanal, [104] SNR'sinde (gerileme tabanı, 20 / 40 MHz): ACK kaçırma F0 1 sembol %5,6 / 6,1; F0 2 sembol %4,8 / 4,3; F1 %3,9 / 4,3; F2 4 bit %5,2 / 5,3; F2 22 bit BLER %4,9 / 3,3; F1 NACK→ACK (−3,3 / −3,9 dB) %0,48 / 0,45.

PRACH: 30 kHz, 2 RX, N_CS = 46; algılama ≥ %99, yanlış alarm ≤ %0,1; [104] / [141] SNR (dB):

| Kanal | A2 | B4 |
|---|---|---|
| AWGN | −12,0 / −11,7 | −16,5 / −16,2 |
| TDLC300-100, 400 Hz ofset | −5,7 / −5,1 | −9,9 / −9,3 |

UL zaman ayarı (hareketli UE, 40 MHz, 30 kHz, senaryo X, G-FR1-A4-32): tip A 12,0 dB ([104] Tablo 8.2.5.2-1).

Kabul: benzetimde [104] değerleri `n_rx = 2` ile sağlanır; hedef pay ≥ 0,5 dB. `n_rx = 1` için aynı testler koşulur, sonuç gerileme tabanı olarak kaydedilir.

Donanımla duyarlılık: [104] 7.2.2 REFSENS (30 kHz, 20–40 MHz, G-FR1-A1-5, veri hızı ≥ %95): geniş alan −95,6 dBm, orta menzil −90,6 dBm. Ön yükselteçsiz B206mini-i sonucu bilgi amaçlı kaydedilir.

---

UL zaman ayarı sınaması (A4-32) TDLC300-400'de, zaman kayması A = 5 µs ve Δω = 0,08 s⁻¹ ile koşar. **Sayım eşiği (karar):** hatası sınırın iki katı olan alıcının geçme olasılığı en çok %5'tir; deneme sayısı buna göre seçilir. On kat uzun sürümü `soak` etiketiyle koşar.

## 9. Açık noktalar

**Karar gereken:**
1. TDD deseni: varsayılan 7D1S2U (5 ms) seçildi; DDDSU UL gecikmesini kısaltır, DL üst sınırını 146,3'ten 125,4 Mb/s'ye indirir (40 MHz, 256QAM).
2. Taşıyıcı merkez frekansı ve yayın izni (n78 içinde ARFCN) belirlenmedi.
3. 10 MHz dış referans (±0,1 ppm için) var mı?
4. Bağımsız doğrulama için Sionna ve OAI nrUE'nin kurulması; MathWorks lisansının olup olmadığı.
5. SCF 222 belgesinin özgün metni ad, şirket ve e-posta isteyen formla indiriliyor; form doldurulmadı. Özgün metin istenirse kullanıcı indirmelidir.

**Doğrulanamadı:**
- Doğrulanamadı: B206mini-i iç saat doğruluğu; [B206] bu değeri vermiyor.
- Doğrulanamadı: B206mini-i'ye özgü MCR aralığı; [UHD] B200 serisi için genel aralık veriyor.
- Doğrulanamadı: 46,08 MS/s'de eşzamanlı RX + TX (hesap: 368,6 MB/s) akışının bu dizüstünde kayıpsız sürdüğü; ölçülmedi.
- Doğrulanamadı: Üç yerin V17.11.0 metni; PDF'te görünmüyor, V15.8.0'daki aynı maddelerden alındı: PDCCH karıştırma c_init'i (7.3.2.3), `dedicated` VRB→PRB eşlemesinin demet boyları (7.3.1.6), CSI-RS eşleme formülü (7.4.1.5.3).
- Doğrulanamadı: Sionna referans vektörlerinin kökeni; depoda belirtilmiyor.
- Doğrulanamadı: SCF 222 alan adları ve değer aralıkları; yalnızca [FAPI-M] ve [FAPI-S] üzerinden incelendi.
- Doğrulanamadı: LDPC çözücüsünün sönümlemeli kanalda BP'ye göre kaybı; AWGN'de QPSK–256QAM ile ölçüldü (4.1, 8.2).
- Doğrulanamadı: 5.4'teki UL çözme süreleri. Çevrimler ölçüldü; 2,1 / 1,5 GHz süreleri, kesintiler ve atama zaman adımlı hesaptır. Sabitlenmiş frekansta, yalıtılmış CPU'larda, RT öncelikleriyle ve DL yüküyle birlikte ölçülmedi.
- Doğrulanamadı: Ortak planın (5.4) yalıtılmış CPU 0'daki süresi ve gerçek iş çalmayla sapması; denetim süresi taslakla, sapma hesapla bulundu.
- Doğrulanamadı: Ölçülen hız oranının (5.4, r_i) gerçek yük değişiminde yakınsaması; 5.4'te "hız biliniyor" denen payların tümü oranın yakınsadığı durumun hesabıdır.
- Doğrulanamadı: Maliyet modelinin (5.4) NEON'da sapması. x86'da üretim çözücüsüyle, 32'nin katı olmayanlar dahil 9 Z_c'de ölçüldü: P'de en çok %2,4, E'de %4,3, ortalama ≤ %1,5.
- Doğrulanamadı: CPU 4–5'teki USB ve örnek dönüştürme yükünün CPU 6–7 LDPC çevrimine etkisi; gerçek radyo akışıyla ölçülmedi.
- Doğrulanamadı: 6.4'teki DL bitiş anları; hedef sürelerle yapılan hesaptır, MAC ve DL L1 kodu yokken ölçülemez.
- Doğrulanamadı: `CudaL1`'in ve NEON çekirdeklerinin 6.5'teki süre sözleşmesini tuttuğu; bu belgedeki hiçbir süre onlara ait değildir (`orin-nx.md`).
- Doğrulanamadı: 5.1 ve 5.4'te ölçülen kısmı yazılmayan tüm hedef süreler; üretim kodu yokken ölçülemez.
- Doğrulanamadı: PUSCH DTX için standart algılama sınırı; [104] Bölüm 8'de bulunmadı.
- Doğrulanamadı: TDD anahtarlamada B206mini-i TX/RX geçiş süresi ve TX kapalıyken sızıntı.
