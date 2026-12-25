# gStack gNB L2/L3 Tasarımı

Kapsam: MAC, RLC, PDCP, SDAP, RRC, NGAP, N3 GTP-U ve ASN.1. Referans hücre: n78, 30 kHz SCS, TDD, 1x1; boyutlandırma 40 MHz, ilk doğrulama 20 MHz.

Kapsam dışı: L1 ve L1–L2 mesaj tanımları (`phy.md`), çekirdek ağ (`core-network.md`), CPU ataması, derleme, SDR ve test altyapısı (`platform.md`).

Gösterim:
- `[321] 5.4.5` = kaynak kısaltması + madde. Liste Bölüm 0'dadır.
- **karar** = bu tasarımın seçimi. **hesap** = verilen formülle bulunan değer. **hedef** = ölçülmemiş tasarım hedefi. **ölçüm** = bu makinede ölçülmüş değer (komut ve koşul Bölüm 14).
- Slot numaraları TDD periyodu içindedir (0…9), aksi belirtilmedikçe.

İçindekiler: 0 Kaynaklar · 1 Genel yapı · 2 MAC · 3 RLC · 4 PDCP · 5 SDAP · 6 RRC · 7 NGAP ve GTP-U · 8 ASN.1 · 9 Bellek ve veri yolu · 10 Arayüzler · 11 Thread gereksinimleri · 12 Modüller · 13 Doğrulama · 14 Ölçümler · 15 Açık noktalar

---

## 0. Kaynaklar

**Karar:** Standart tabanı 3GPP Release 17'dir. ASN.1 tanımları TS 38.331 V17.18.0 ve TS 38.413 V17.15.0'dan alınır.

ETSI yayınlarının ortak kökü: `https://www.etsi.org/deliver/etsi_ts/`

| Kısaltma | Belge | Yol |
|---|---|---|
| [300] | TS 38.300 V17.17.0 | `138300_138399/138300/17.17.00_60/ts_138300v171700p.pdf` |
| [304] | TS 38.304 V17.11.0 | `138300_138399/138304/17.11.00_60/ts_138304v171100p.pdf` |
| [306] | TS 38.306 V17.17.0 | `138300_138399/138306/17.17.00_60/ts_138306v171700p.pdf` |
| [321] | TS 38.321 V17.15.0 | `138300_138399/138321/17.15.00_60/ts_138321v171500p.pdf` |
| [322] | TS 38.322 V17.4.0 | `138300_138399/138322/17.04.00_60/ts_138322v170400p.pdf` |
| [323] | TS 38.323 V17.5.0 | `138300_138399/138323/17.05.00_60/ts_138323v170500p.pdf` |
| [331] | TS 38.331 V17.18.0 | `138300_138399/138331/17.18.00_60/ts_138331v171800p.pdf` |
| [37324] | TS 37.324 V17.0.0 | `137300_137399/137324/17.00.00_60/ts_137324v170000p.pdf` |
| [211] | TS 38.211 V17.11.0 | `138200_138299/138211/17.11.00_60/ts_138211v171100p.pdf` |
| [212] | TS 38.212 V17.13.0 | `138200_138299/138212/17.13.00_60/ts_138212v171300p.pdf` |
| [213] | TS 38.213 V17.14.0 | `138200_138299/138213/17.14.00_60/ts_138213v171400p.pdf` |
| [214] | TS 38.214 V17.16.0 | `138200_138299/138214/17.16.00_60/ts_138214v171600p.pdf` |
| [133] | TS 38.133 V17.23.0 | `138100_138199/138133/17.23.00_60/ts_138133v172300p.pdf` |
| [412] | TS 38.412 V17.1.0 | `138400_138499/138412/17.01.00_60/ts_138412v170100p.pdf` |
| [413] | TS 38.413 V17.15.0 | `138400_138499/138413/17.15.00_60/ts_138413v171500p.pdf` |
| [414] | TS 38.414 V17.0.0 | `138400_138499/138414/17.00.00_60/ts_138414v170000p.pdf` |
| [415] | TS 38.415 V17.1.0 | `138400_138499/138415/17.01.00_60/ts_138415v170100p.pdf` |
| [281] | TS 29.281 V17.5.0 | `129200_129299/129281/17.05.00_60/ts_129281v170500p.pdf` |
| [501] | TS 33.501 V17.16.0 | `133500_133599/133501/17.16.00_60/ts_133501v171600p.pdf` |
| [401] | TS 33.401 V17.7.0 | `133400_133499/133401/17.07.00_60/ts_133401v170700p.pdf` |
| [23501] | TS 23.501 V17.15.0 | `123500_123599/123501/17.15.00_60/ts_123501v171500p.pdf` |
| [23502] | TS 23.502 V17.15.0 | `123500_123599/123502/17.15.00_60/ts_123502v171500p.pdf` |
| [24501] | TS 24.501 V17.18.1 | `124500_124599/124501/17.18.01_60/ts_124501v171801p.pdf` |

| Kısaltma | Kaynak |
|---|---|
| [ASN-RRC] | https://www.3gpp.org/ftp/Specs/archive/38_series/38.331/38331-hi0.zip |
| [ASN-NGAP] | https://www.3gpp.org/ftp/Specs/archive/38_series/38.413/38413-hf0.zip |
| [ASN1C-M] | https://github.com/mouse07410/asn1c (commit 8.1'de) |
| [ASN1C-636] | https://github.com/mouse07410/asn1c/issues/636 ; düzeltme https://github.com/mouse07410/asn1c/pull/637 |
| [ASN1C-V] | https://github.com/vlm/asn1c |
| [ASN1SCC] | https://github.com/esa/asn1scc |
| [ASN1TOOLS] | https://github.com/eerimoq/asn1tools |
| [PYCRATE] | https://github.com/pycrate-org/pycrate |
| [OAI-CM] | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/CMakeLists.txt |
| [OAI-RRC] | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/openair2/RRC/NR/MESSAGES/CMakeLists.txt |
| [OAI-BH] | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/cmake_targets/tools/build_helper |
| [OAI-F] | https://github.com/OPENAIRINTERFACE/openairinterface5g/blob/develop/doc/FEATURE_SET.md |
| [OAI-P] | https://github.com/OPENAIRINTERFACE/openairinterface5g/tree/develop/openair2/LAYER2/nr_pdcp |
| [OAI-Z] | https://raw.githubusercontent.com/OPENAIRINTERFACE/openairinterface5g/develop/radio/zmq/README.md |
| [O5GS-A] | https://raw.githubusercontent.com/open5gs/open5gs/main/lib/asn1c/support/README.md |
| [O5GS-AMF] | https://raw.githubusercontent.com/open5gs/open5gs/main/configs/open5gs/amf.yaml.in |
| [O5GS-SMF] | https://raw.githubusercontent.com/open5gs/open5gs/main/configs/open5gs/smf.yaml.in |
| [F5GC] | https://raw.githubusercontent.com/free5gc/free5gc/main/config/amfcfg.yaml |
| [WS] | https://raw.githubusercontent.com/wireshark/wireshark/master/epan/dissectors/ + `packet-nr-rrc.c`, `packet-ngap.c`, `packet-mac-nr.c`, `packet-rlc-nr.c`, `packet-pdcp-nr.c` |
| [SRSUE] | https://docs.srsran.com/projects/project/en/latest/tutorials/source/srsUE/source/index.html |
| [UERANSIM] | https://github.com/aligungr/UERANSIM |
| [IPSEC-MB] | https://github.com/intel/intel-ipsec-mb |
| [NG114] | GSMA NG.114 V11.0 (2026-09-22): https://www.gsma.com/newsroom/wp-content/uploads/NG.114-v11.0.pdf |
| [ROHC] | https://github.com/didier-barvaux/rohc (etiket `rohc-2.3.0`, commit `47b41f3c28bdc49b307f10b07295e4bac11f6aef`) |
| [O5GS-F] | https://open5gs.org/open5gs/features/ |

---

## 1. Genel yapı

```
            N2 (SCTP)                    N3 (UDP 2152)
               │                              │
        ┌──────┴───────┐               ┌──────┴──────┐
        │ NGAP │ RRC   │  komut/olay   │ GTP-U       │
        │ SRB PDCP     ├──────────────►│ SDAP        │
        │   (CP)       │               │ DRB PDCP(UP)│
        └──┬────────▲──┘               └──┬───────▲──┘
   komut,  │        │ CCCH, SRB UL,       │ RLC   │ RLC SDU (UL),
   SRB SDU ▼        │ olaylar             ▼ SDU   │ teslim bildirimi
        ┌───────────┴─────────────────────────────┴──┐
        │ RLC (UM/AM)    │ MAC │ zamanlayıcı  (SLOT) │
        └───────────▲───────────────────┬────────────┘
             L1–L2 mesajları (phy.md Bölüm 6)
```

- **SLOT**, **UP**, **CP** üç yürütme bağlamıdır. Her durum nesnesinin tek sahibi vardır. Bağlamlar yalnızca SPSC halkalarla konuşur; kilit yoktur.
- SRB PDCP, CP bağlamındadır: anahtar etkinleştirme ile RRC mesaj sırası aynı thread'de kesinleşir.
- DRB PDCP, UP bağlamındadır: slot yolu şifreleme yükü taşımaz.
- RLC, SLOT bağlamındadır: PDU boyu, zamanlayıcının verdiği TB boyuyla aynı anda belirlenir.
- gNB CU/DU olarak ayrılmaz; F1 ve E1 yoktur (karar).

UE sınırı: `max_ue` yapılandırılır, varsayılan 32 (karar).

---

## 2. MAC

### 2.1 Slot akışı

`phy.md` 6.2'ye göre L1, slot n − 1'in son örneği alınınca `SlotIndication` verir. L2, m = `target` = n + L + 1 slotunu hazırlar (L = `dl_lead_slots`, varsayılan 2). `ran-slot`'u iki olay uyandırır: `ind_slot`'taki tik ve `ind_dl`'deki `Control` (`phy.md` 6.1); hücre dururken `l2_cmd` de uyandırır (10.2).

**Teslim sınırı** (`phy.md` 6.4): `DlSlotRequest` L1'e en geç T(m) − (270 + B) µs'de verilir. B, L1 arka ucunun bildirdiği `L1::dl_budget_us()`'tur; L2 kodunda sabit sayı bulunmaz. Örnekler: B = 220 → T(m) − 490 µs (40 MHz'te `CpuL1`; `CudaL1`), B = 120 → T(m) − 390 µs (20 MHz'te `CpuL1`), B = 280 → T(m) − 550 µs (`CudaL1`'in yedek kipi). Sınır L'ye bağlı değildir. Olağan teslim T(m) − 1250 µs'dir. `UlTtiRequest`, m'nin ilk UL sembolünden önce verilir. `ran-slot` ve `l1-dl` aynı CPU'daysa eşit önceliktedir (`SCHED_FIFO` F80): `ran-slot` başlamış DL slotunu kesmez, tik en çok 220 µs bekler.

Her `SlotIndication`'da sıra:

1. `l2_cmd`'yi boşalt: UE ekle/değiştir/sil, taşıyıcı komutları (9.5), sistem bilgisi, paging.
2. L1 bildirimlerini (`PhyIndication`) `ind_ul`, `ind_dl`, `ind_tx`, `ind_rx` sırasıyla boşalt: `CrcEntry`, `RxDataEntry`, `UciEntry`, `ControlResponse`, `RachEntry`, `ErrorIndication`.
3. UL MAC PDU'larını ayır; RLC'ye ver; BSR/PHR/C-RNTI güncelle.
4. RLC zamanlayıcılarını ilerlet (zaman birimi slot).
5. UP ve CP'den gelen RLC SDU'larını 9.5'teki kabul kuralıyla kuyruğa al. `dl_srb`'nin başındaki SDU'ya bakılır; ardından `l2_cmd` boş değilse o tikte `dl_srb`'den artık alınmaz, SDU halkada kalır ve sonraki tikte, komutlar uygulandıktan sonra alınır. SDU, CP'nin ondan önce yazdığı `ReconfigureUe`'nin mesajı olabilir (10.3) ve onunla aynı `epoch`'u taşır. `dl_sdu`'da bu gerekmez: bir komuta bağlı ilk SDU SLOT'ta henüz etkin olmayan bir `epoch` taşır, 9.5'in 2. kuralı onu yakalar.
6. m slotunu çizelgele (2.4). Tik içi sıra (karar):
   1. `DlGrid::advance`, `PucchAllocator::advance`, `RandomAccess::advance`.
   2. `Scheduler::begin_slot`: jeton kovaları, ortalamalar, bu slotta verilecek UL izinleri.
   3. Yayın: SIB1, diğer SI, paging (2.5).
   4. `held` = `Scheduler::hold_ul_places`: UL izinlerinin PDCCH yerleri. DL, UL'den önce çizelgelenir, çünkü izin verildikten sonra onayı o UL slotuna düşen PDSCH çizelgelenemez ([213] 9). Oysa slot, bir UL slotuna izin verebilen son DL slotu olabilir (2.2). `held`, yalnız sonraki slotlarda şansı kalmayan izinlerin PRB'leridir.
   5. `RandomAccess::schedule_dl(…, held)`: RAR, Msg4, PDCCH emri. `held`'e değen adayı almaz, gerekirse sonraki slotu bekler.
   6. `Scheduler::schedule_dl`.
   7. `RandomAccess::schedule_msg3_repetition(…, held)`, ardından `Scheduler::schedule_ul`.
   8. m'de UL varsa `PucchAllocator::build`, `RandomAccess::add_prach`.
7. MAC PDU'larını kur (RLC PDU çek).
8. `DlSlotRequest` (`DlTtiRequest` + `UlDciRequest` + `TxDataRequest`) ve `UlTtiRequest` (`pusch_due` dahil, 2.3) gönder.
9. `sched_yield()` çağır: aynı CPU'da bekleyen `l1-dl`, birikmiş tiklerden önce çalışır (`phy.md` 6.4).

Bir DL slotunun `LateRequest` veya `SlotMissed`'i o slotun tikinden önce gelirse slota hiçbir şey çizelgelenmez; L1'e boş `DlSlotRequest` gider (SSB slotunda `SsbPdu` ile). Bir tikte en çok 512 `dl_sdu` alınır (karar); kalanı sonraki tiktedir.

**Stop:** MAC, Stop'tan sonra `ControlResponse` gelene kadar (en çok 4 slot, `phy.md` 6.4) `DlSlotRequest` ve `UlTtiRequest` göndermez, bildirim halkalarını boşaltmayı sürdürür. `ControlResponse`'tan sonra `ind_ul` ve `ind_rx`'i bir kez daha boşaltır; ancak bundan sonra HARQ durumunu siler veya yeni Config gönderir.

Slot başına PDU sayısı `phy.md` 6.3 sınırlarını aşmaz: 8 PDSCH, 8 PUSCH, 32 PUCCH. Bir UE bir slotta en çok bir PUCCH gönderdiğinden (2.13) 32 UE için PUCCH sınırı yeterlidir.

Kaynak ızgarası, ileriye doğru 40 slotluk dairesel tablodur: DL PRB × sembol grubu, PDCCH REG, UL PRB, PUCCH kaynakları. K1/K2 ile ileri slotlara yapılan ayırmalar bu tabloya hemen yazılır.

### 2.2 TDD deseni ve zamanlama

Referans desen `phy.md` 1.5'tekiyle aynıdır: 5 ms, 7D + S (6D : 4G : 4U) + 2U. Zamanlayıcı deseni sabit varsaymaz. K1, K2 ve Msg3 tabloları açılışta `TddPattern`'den üretilir ve aşağıdaki kısıtlarla süzülür.

| Kısıt | Formül (μ = 1, işlem yeteneği 1) | Değer | Kaynak |
|---|---|---|---|
| HARQ-ACK en erken | T_proc,1 = (N1 + d)·sembol; N1 = 13 (ek DMRS varken) | 463,8 µs | [214] 5.3, Tablo 5.3-1 |
| PUSCH en erken | T_proc,2 = (N2 + d2,1)·sembol; N2 = 12, d2,1 = 1 | 463,8 µs | [214] 6.4, Tablo 6.4-1 |
| Aynı slotta başka PUCCH veya PUSCH ile çakışan HARQ-ACK ve PUSCH | (N1 + d + 1)·sembol; (N2 + d2,1 + 1)·sembol | 499,5 µs | [213] 9.2.5 |
| Msg4 ACK en erken | N_T,1 + 0,5 ms | 963,8 µs | [213] 8.4 |
| Msg3 en erken | N_T,1 + N_T,2 + 0,5 ms | 1391,9 µs | [213] 8.3 |
| Msg3 slotu | n + K2 + Δ, Δ = 3 | — | [214] Tablo 6.1.2.1.1-5 |
| UL öne alma | N_TA,offset = 25600·Tc | 13,0 µs | [133] Tablo 7.1.2-2 |

Sembol süresi 35,677 µs (hesap: (2048 + 144)·κ·Tc/2).

HARQ-ACK, aynı slotta PUSCH veya başka PUCCH ile çakışabildiğinden K1 ve K2 bir sembol fazlasıyla süzülür: (N1 + d1,1 + 1) ve (N2 + d2,1 + 1) sembol = 499,5 µs ([213] 9.2.5). PDSCH slot sonunda bitince K1 = 2 bu yüzden geçersizdir: öne alma düşülünce 487,0 µs kalır (hesap: 500 − 13,0).

Referans desende geçerli değerler (hesap: PDSCH S = 1, slot sonuna kadar; UL kaynağı sembol 0'da başlar; PDCCH en çok 2 sembol):

| DL slotu | K1, veri → UL slotu | K1, Msg4 | K2, PUSCH | Msg3 K2 (Δ hariç) |
|---|---|---|---|---|
| 0 | 8→8 | 8 | 8 | 5, 6 |
| 1 | 7→8, 8→9 | 7, 8 | 7, 8 | 4, 5 |
| 2 | 6→8, 7→9 | 6, 7 | 6, 7 | 3, 4 |
| 3 | 5→8, 6→9 | 5, 6 | 5, 6 | 2, 3 |
| 4 | 4→8, 5→9 | 4, 5 | 4, 5 | 1, 2 |
| 5 | 3→8, 4→9 | 3, 4 | 3, 4 | 1 (→9) |
| 6 | 3→9 | 3 | 2, 3 | yok |
| 7 (S) | 2→9 | yok | 2 (→9) | 8 (→8, sonraki periyot) |

SIB1 listesi K2 = 1…8 olduğundan slot 6'da RAR gönderilmez; slot 7'deki RAR, K2 = 8 ile aynı UL slotuna (18) ulaşır.

Kararlar:
- **K0 = 0.** PDSCH, DCI ile aynı slottadır.
- **K1:** slot 0–3 → UL slotu 8; slot 4–7 → UL slotu 9. Değerler {8, 7, 6, 5, 5, 4, 3, 2}. Her PUCCH en çok 4 PDSCH onayı taşır. Sıra korunur: sonra başlayan PDSCH'in onayı öncekinden önce gelemez ([214] 5.1).
- `dl-DataToUL-ACK` = {1, 2, …, 8}. DCI 1_0'ın sabit kümesi de {1…8}'dir ([213] 9.2.3); iki DCI aynı tabloyu kullanır.
- **K2:** SIB1'deki `pusch-TimeDomainAllocationList` = {K2 = 1…8, S = 0, L = 14, tip A}. RAR, Msg3 ve DCI 0_0/0_1 aynı listeyi kullanır.
- **UL izin sırası:** UE'ye bir PUSCH için izin verildikten sonra, PDCCH'si daha geç biten bir izin o PUSCH'un bitişinden önce başlayan PUSCH çizelgeleyemez ([214] 6.1). Slot 19 izni önce verilirse, tik 13'te kararlaştırılan slot 18 izni geçersiz olur. Zamanlayıcı kuralları (karar):
  1. UE başına `last_ul_slot` tutulur. Sonraki DL slotlarında verilen izin yalnızca `last_ul_slot`'tan sonraki bir UL slotuna olabilir. DCI 0_0, DCI 0_1, yeni veri, yeniden iletim ve önceden verilen izin aynı kurala girer.
  2. Periyodun ikinci UL slotuna (9) izin, UE'nin birinci UL slotu (8) kararı kapanmadan verilmez. Karar, slot 8 izni yazılınca veya slot 8'e izin verebilen son DL slotu (6) geçince kapanır.
  3. UE'nin önceki slot 8'de sonucu beklenen PUSCH'u varsa yeni slot 8 kararı sonuç gelince, en geç karar tikinde (2.3) verilir.
  4. Bir UE'ye bir DL slotunda en çok bir UL izni yazılır.

  Sonuç (hesap): slot 18'in son izni DL slotu 16'da, slot 19'unki DL slotu 17'dedir; karar tikindeki iki yeniden iletim izni de sırayı bozmaz.
- **UL izninden sonra PDSCH yok:** UE, bir UL slotu için PUSCH izni aldıktan sonra, onayı aynı slota düşen yeni bir PDSCH DCI'sı beklemez ([213] 9; HARQ-ACK o PUSCH'a bindirilir). Zamanlayıcı kuralları (karar):
  1. Bir tikte önce DL, sonra UL çizelgelenir. Aynı DL slotundaki PDSCH onayı, izindeki UL DAI'ye girer.
  2. UL izni yazıldıktan sonraki DL slotlarında, onayı o UL slotuna düşen PDSCH o UE'ye verilmez; K1 başka slota kaydırılmaz. Erken verilen UL izni bu yüzden UE'nin aradaki DL slotlarını kapatır: slot 8'e DL slotu 0'da verilen izin, 1–3'ü (hesap).
- **PUCCH önceliği:** PUCCH, ızgaraya PUSCH'tan önce yazılır. PUCCH bandı (2.13) bir PUSCH'a yalnızca iki koşul birlikte tutarsa açılır (karar): o slotta başka kullanıcının PUCCH'i yoktur; o slota onay ekleyebilecek DL slotu kalmamıştır. İkincisi slot 8'de DL slotu 3'ten, slot 9'da DL slotu 7'den itibaren sağlanır (hesap: yukarıdaki K1 kararı). Böylece verilmiş bir PUSCH hiçbir HARQ-ACK'in yerini almaz.
- **Ortak onay slotunda PUSCH yok** (karar): UE'nin ortak PUCCH kaynağında onayı (Msg4) olan UL slotunda ona PUSCH verilmez; UE onayı PUSCH'a bindirirdi ([213] 9). Kural `UlGrid::pusch_free()`'dedir, onayı kimin yazdığına bakmaz. TB değişirse veya DL slotu yayına çıkmamışsa engel kalkar.
- **DCI 0_0 ile onay aynı slota düşmez:** 2.4.
- **PDSCH zaman listesi:** {S = 1, L = 13} normal slot, {S = 1, L = 5} özel slot; tip A, K0 = 0. SIB1'den önce varsayılan tablo A kullanılır; satır 1: S = 2, L = 12 ([214] Tablo 5.1.2.1.1-2).

### 2.3 HARQ

| Konu | DL | UL |
|---|---|---|
| Süreç sayısı | 16 (`nrofHARQ-ProcessesForPDSCH = n16`) | 16 ([214] 6.1) |
| Yapı | Eşzamansız, uyarlamalı | Eşzamansız, uyarlamalı |
| Varsayılan (RRC öncesi) | 8 ([214] 5.1) | 16 |
| En çok iletim | 4 (karar) | 4 (karar) |
| RV sırası | 0, 2, 3, 1 | 0, 2, 3, 1 |

Yeniden kurmadan `ActivateConfig`'e kadar en çok 8 DL HARQ süreci kullanılır: `nrofHARQ-ProcessesForPDSCH`, `spCellConfig` ile bırakılmıştır ([214] 5.1).

16 DL süreci gerekçesi (hesap; L = 2). HARQ-ACK'in hedefi tik u + 2, kesin sınırı tik u + 3'tür (`phy.md` 5.4):

| `UciEntry` | Slot 0–3'ün süreci yeniden kullanılır | Slot 4–7'ninki | Aynı anda dolu | En uzun yeniden iletim gecikmesi |
|---|---|---|---|---|
| Tik u + 2'de | Slot 13 | Slot 14 | ≤ 11 | 13 slot = 6,5 ms |
| Tik u + 3'te | Slot 14 | Slot 15 | ≤ 12 | 14 slot = 7 ms |

Tik u + 2'de gelmemiş `UciEntry` DTX değildir: süreç meşgul kalır, girdi gelince işlenir. Girdi u + 3'ten de geç gelirse her ek tik en çok bir süreç daha doldurur; 16 süreç tik u + 7'ye kadar yeter (`phy.md` 6.4). 8 süreç DL'i boş bırakırdı. UL'de yeniden iletim gecikmesi 10 slot = 5 ms'dir.

**UL karar tiki, `UlTtiRequest.pusch_due`** (hesap). UL slotu u'nun yeniden iletimi, aynı TDD konumundaki sonraki UL slotu u' = u + 10'a çizelgelenir. m_son(u'), 2.2'deki K2 tablosunda u'ye geçerli izin verebilen son DL slotudur:

k* = m_son(u') − (L + 1)

| u | u' | m_son | k*, L = 2 |
|---|---|---|---|
| 8 | 18 | 16 (K2 = 2) | u + 5 = 13 |
| 9 | 19 | 17 (S, K2 = 2) | u + 5 = 14 |

- K2 = 1 geçersizdir: 1 sembollük PDCCH'ten PUSCH'a, öne alma düşülünce 450,8 µs kalır; T_proc,2 463,8 µs'dir.
- L = 1'de k* = u + 6, L = 3'te u + 4. k* < u + 2 çıkarsa bir sonraki periyodun aynı konumu alınır; L1 daha erken tiki `MsgSlotErr` ile reddeder (`phy.md` 6.4).
- MAC k*'ı açılışta K2 tablosundan üretir ve PUSCH taşıyan her `UlTtiRequest`'e yazar.
- Sonuç daha erken gelirse hemen kullanılır: slot 9'un sonucu tik 13'te hazırsa süreç slot 18'e çizelgelenebilir. Gelmediyse süreç meşguldür ve slot 18 başka süreçle doldurulur.
- Sonuç k*'dan sonra gelirse DTX veya hata sayılmaz: süreç o ana kadar meşguldür, UL slotu başka sürece verilir. Sonuç geldiği tikte işlenir; yeniden iletim gerekiyorsa u + 20'ye kalır (`phy.md` 6.4).
- PDCCH'ye sığmayan yeniden iletim bir sonraki periyoda kalır.

Kurallar:
- Bir süreç için onay iletimi bitmeden yeni PDSCH gönderilmez ([214] 5.1).
- DL TB, onaya kadar HARQ tamponunda bitişik durur; yeniden iletim MAC PDU'yu yeniden kurmaz.
- TBS yeniden iletimde değişmez; MCS 29–31 (tablo 1) / 28–31 (tablo 2) yalnızca yeniden iletim içindir ([214] Tablo 5.1.3.1-1, 5.1.3.1-2).
- 4 iletim de başarısızsa süreç boşaltılır, kayıp RLC AM'e bırakılır. UL'de bu süreç için `HarqRelease` gönderilir. MAC, RLC'ye `harq_failure` bildirmez; RLC kendi durum raporuyla kurtarır.
- **DL'de TB, UE'nin DCI'sını aldığı kanıtlanmadan bırakılmaz** (karar). UE yeni TB'yi yalnız NDI'nin değişmesinden anlar; daha önce çözdüğü TB'yi ACK'ler ama yeniden teslim etmez ([321] 5.3.2.2). UE bir TB'nin hiçbir DCI'sını almadan TB bırakılsaydı, süreçteki sonraki TB'nin NDI'si UE'dekiyle aynı olurdu: UE onu eski TB'nin yinelemesi sayar, ACK gönderir ve TB sessizce kaybolurdu.
  - Kanıt: ACK veya DCI'nın kendisine verilmiş NACK. PUCCH'te yalnızca UE'nin o slota düşen son DCI'sının NACK'i, o kaynağı başka DCI veya CSI göstermiyorsa kanıttır. Öbür NACK'ler, UE'nin almadığı DCI'nın DAI boşluğuna yazılmış olabilir ([213] 9.1.3.1); PUSCH'ta boyu UL DAI belirleyebildiğinden hiçbiri kanıt değildir. Msg4'ün ortak kaynaktaki NACK'i her zaman kanıttır.
  - Kanıt yokken sınır 8 NACK'tir; RV 0, 2, 3, 1, 0, … diye döner. UL'de sürekli verisi olan UE'nin bütün onayları PUSCH'ta gider ve kanıt hiç oluşmaz; sınır olmasaydı sinyal birden kötüleşince süreçler eski TB'lerle dolu kalırdı (denetim benzetimi: bir TB'ye en çok 271 iletim). UE'nin 8 DCI'nın hepsini kaçırma olasılığı %1 kayıpta 10⁻¹⁶, %20'de 2,6·10⁻⁶'dır (hesap). `Dtx` ve `NotProcessed` sayılmaz ve TB'yi bırakmaz.
- **Algılama durumları** (`DetState`; alanlar ve L1 davranışı `phy.md` 6.1, 6.3):

| Durum | Alan | Sonraki iletim |
|---|---|---|
| HARQ-ACK alınamadı (PUCCH F0/F2, PUSCH üstü UCI) | `UciEntry.harq`: `detection.state = Dtx` veya `crc = Fail` | PDSCH, aynı NDI ve RV 0 |
| HARQ-ACK'e bakılmadı | `UciEntry.harq`: `detection.state = NotProcessed` | PDSCH, aynı NDI ve RV 0 |
| PUSCH yok, TB'nin ilk iletimi | `CrcEntry.pusch.state = Dtx` | Aynı NDI, RV 0, `new_data = true` |
| PUSCH yok, TB'nin yeniden iletimi | `CrcEntry.pusch.state = Dtx` | Aynı NDI, **aynı RV**, `new_data = false`: L1'deki önceki LLR'ler korunur |
| PUSCH'a bakılmadı (geç istek, geçersiz PDU, iptal, Stop) | `CrcEntry.pusch.state = NotProcessed` | `Dtx` satırlarıyla aynı: ilk iletimse RV 0 ve `new_data = true` (kod oransız yinelemede `false`, 2.4), değilse aynı RV ve `new_data = false` |
| PUSCH var, CRC hatalı | `pusch.state = Present`, `tb_ok = false` | RV sırası sürer, `new_data = false` |
| Çözme süre sınırında kesildi | `deadline_hit = true` | RV sırası sürer, `new_data = false` |
| `tb_ul` havuzu boş | `pusch.state = Present`, `tb_ok = false` ve `Crc`'den önce gelen `PoolExhausted` (`phy.md` 6.1) | RV sırası sürer, `new_data = false` |

  "İlk iletim": sürecin bu TB için `Present` sonuç almış iletimi yoktur; L1'de kaydı da yoktur.

| Sonuç | İletim sayısı | OLLA | PDCCH AL | 2.12 DTX sayacı |
|---|---|---|---|---|
| `Dtx` | Yazılmaz | Yazılmaz | Bir kademe artar | Artar |
| `NotProcessed` | Yazılmaz | Yazılmaz | Değişmez | Değişmez |
| `deadline_hit`, `PoolExhausted` | Yazılır | Yazılmaz | Değişmez | Sıfırlanır |

  - Aynı TB'de art arda 4 `NotProcessed` (karar) iç hata sayılır, sayaç artar. UL süreci `HarqRelease` ile bırakılır; DL TB'si bırakılmaz, yinelenir (yukarıda).
  - `UlTtiRequest` için `LateRequest` beklentiyi kapatmaz: gönderilen her PDU'nun `CrcEntry` ve `UciEntry`'si yine gelir (`phy.md` 6.4). Süreç o girdi gelene kadar meşguldür.
- **`HarqRelease`** (`UlTtiRequest.harq_release`, `phy.md` 6.1): UL süreç 4 iletim sonunda bırakılınca o sürecin biti; UE silinince, C-RNTI değişince, MAC sıfırlanınca ve `timeAlignmentTimer` dolunca eski RNTI için `0xFFFF`; Msg3 çözüldükten ve TC-RNTI bırakıldıktan sonra TC-RNTI için süreç 0; C-RNTI CE'li Msg3 yanıtlanınca o C-RNTI için UL süreç 0 (2.6). Slot başına 32 kayıt sınırını aşanlar sonraki slota kalır; istekte PUSCH'u olan RNTI'nin kaydı kalmaz, öne alınır: sonraki istekte gelseydi L1, sürecin yeni TB'sini bırakırdı. RNTI, `HarqRelease` gönderilmeden yeniden verilmez.
- **Yanlış ACK'e karşı** (karar): gNB'nin yanlış okuduğu ACK, RLC UM'de kalıcı kayıptır; AM'de TB'yi ancak RLC kurtarır. MAC bu yüzden kaçmış bir DCI'nın ACK okunabileceği hiçbir onay düzenini kurmaz: 2+ bitlik onayda DCI başına ayrı F0 kaynağı (2.13), UL DAI'siz PUSCH'ta onay yok (2.4).
  - **CSI slotu istisnadır:** orada UE'nin iki F2 kaynağı vardır ve biri CSI'nindir; ayrı kaynak kuralı slota tek onay bırakırdı. Bu, tek UE'nin DL slotlarının 3/32'sini boşaltır; DL tepe hızı 0,91 katına iner ve kabul sınırı 0,9'a (13) pay kalmaz (hesap).
  - Aynı kaynakta dört DCI'ya kadar onaya izin verilir, çünkü eksik yanıt CSI alanından anlaşılır. UE d DCI kaçırmışsa bit dizisi d bit kısadır; HARQ-ACK, SR ve CSI bu sırayla tek dizidir ([212] 6.3.1.1.3) ve kod doğrusaldır (5.3.3.3), bu yüzden gNB CSI'nin son d bitini 0 okur. Son d bit 0 değilse hiçbir DCI kaçmamıştır ve ACK kesindir.
  - Son d bit 0 ise durum ayırt edilemez: MAC o ACK'i `Dtx` sayar, TB aynı NDI ve RV 0 ile yinelenir. Aynı okumanın CQI'si de kaymış olabilir ve `cqi_in_doubt` ile işaretlenir (2.9). Aynı işaret, etkin ve hazırlanan yapılandırmadan yalnız birinin SR'ı o slota düştüğünde de konur: UE'nin SR biti yazıp yazmadığı bilinmez, CSI bir bit kayabilir. Bedeli, UE'nin zaten çözdüğü bir TB'nin yeniden gönderilmesidir; kayıp olmaz. CQI 15'te hiç, rastgele CQI'de DL TB'lerinin yaklaşık %0,4'ünde görülür (benzetim, `tests/ran/grid`, 32 UE, 2·10⁶ slot).
- **Tek başına bırakılan UL süreç ve şüpheli NDI** (karar). Bırakılan süreç hemen boştur, son NDI'si saklanır, sonraki izin yeni TB'dir ve NDI çevrilir. UE'nin tamponu ise boşalmaz: süreç 0'da Msg3, dört `NotProcessed`'dan sonra eski TB durur. UE, NDI'yi süreçte en son gördüğü değerle karşılaştırır ([321] 5.4.2.1). Bırakılan TB'nin DCI'sını almamışsa çevrilen NDI ona yeni değildir ve tampondakini yineler; `Dtx` iletim sayısına yazılmadığından süreç aynı NDI ile kilitlenirdi. Kurallar:
  1. Süreç, `Present` sonuç gelene kadar "UE bu NDI'yi biliyor" saymaz; CRC hatalı `Present` de yeter, çünkü UE izni almıştır. Bilinmiyorken tek başına bırakılan süreç şüphelidir.
  2. Şüpheli süreçte başlayan TB tek kez iletilir. İlk sonucu `tb_ok` değilse (`Dtx` ve `NotProcessed` dahil) yinelenmez, süreç yeniden bırakılır, OLLA'ya yazılmaz; sonraki TB'de NDI yine çevrilir. **Zamanlayıcının hiç duyulmadan bıraktığı TB'den sonra ise çevrilmez** (2.4: PRB'si kalmayan TB): sonraki TB aynı NDI ile başlar, NDI ancak `Present` geldikten sonra çevrilir. İzni kaçırmış UE için çevrilen NDI bir önceki TB'ninkidir; UE, çoktan teslim edilmiş o TB'yi yineler, eski BSR ve PHR işlenir, 2^17 SDU'dan eski PDU'yu RLC ile PDCP yeni sanabilirdi. İzni almış, ama duyulmamış UE bıraktığı TB'yi yineler; o ilk kez teslim edilir. Bedeli: boyu tutmayan ya da yine duyulmayan böyle bir MAC PDU'su kaybolur (%8 DCI kaybında 240 000 slotta 2 yerine 12; benzetim); AM'de RLC toparlar, UM'de kayıptır. Msg3 ve `timeAlignmentTimer` yollarında NDI çevrilir: orada tampondaki Msg3'tür veya boştur.
  3. Şüpheyi `Present` kaldırır. `Dtx` ve `NotProcessed` kaldırmaz: UE o DCI'yı da almamış olabilir.
  4. `timeAlignmentTimer` dolunca bırakılan UL süreçlerinde de aynıdır: bilinmeyen NDI'li süreç şüphelidir. UE'nin zamanlayıcısı daha geç dolabilir (son TA komutunun onayı kaybolmuşsa UE onu daha geç başlatmıştır); o ana kadar tamponları doludur. Zamanlayıcısı dolmuş UE'de tampon boştur ve her izin yenidir, tek iletim kuralı orada yalnızca bir yinelemeyi yeni TB yapar. MAC sıfırlanınca iki tarafta da NDI 0'dır, şüphe yoktur.
  5. Bırakılan sürecin izni UE'dedir; UE o slottaki bütün UCI'sini bu PUSCH'a bindirir. L1'den o slotta PUSCH da PUCCH de istenmez, onaylar `NotProcessed` sayılır ve TB'ler yinelenir.

  Sonuç (tam tarama, `tests/ran/harq`: UE izni almış/almamış, Msg3 duyulmuş/duyulmamış, zaman hizası dolmuş/dolmamış, UE'nin tamponu dolu/boş, altı izinde her kaçırma dizisi): UE'nin art arda aldığı iki izinden biri yeni TB'dir; süreç kilitlenmez.
- **Yayınlanmayan DL slotu:** `ErrorIndication{DlTti, LateRequest}` (`ind_dl`) ve `ErrorIndication{DlTti, SlotMissed}` (`ind_tx`) aynı anlama gelir: o slotun DCI'ları ve PDSCH'leri havaya çıkmamıştır.
  - DL süreçleri, HARQ-ACK beklenmeden hemen yeniden iletim kuyruğuna alınır: aynı NDI, RV 0; kaçan iletim sayılmaz. UE o iletimi hiç görmediğinden [214] 5.1'in onay bekleme kuralı bozulmaz.
  - O slotta verilen UL izinlerinin süreçleri, `CrcEntry` (`Dtx`) gelince ilerler; `PuschPdu` geri alınmaz.
  - Bunlara bağlı `Dtx`; OLLA, AL ve 2.12 sayacına yazılmaz.
  - `PucchPdu.harq_bits` henüz gönderilmediyse yeniden hesaplanır: UE'nin kod kitabı boyunu aldığı son DCI'nın DAI'si belirler ([213] 9.1.3.1), bu yüzden sondaki kaçan DCI'lar sayılmaz, aradakiler NACK bitidir.
  - HARQ'suz yayınlar (SIB1, RAR, paging) yinelenmez; UE'nin kendi yineleme kuralı işler.
  - `ind_tx` doluysa olay düşer; o slotun geri bildirimi olağan DTX sayılır.
- **Sonuçların eşlenmesi (`handle`).** MAC, her `PuschPdu` ve `PucchPdu` için bir kayıt açar. `handle` = kayıt dizini (alt 9 bit) + o dizinin kullanım sayacı (üst 23 bit).

| Kayıt alanı | İçerik |
|---|---|
| `ue`, `rnti`, `slot` | Kimin, hangi slotta |
| `harq_id`, `tb_seq` | UL süreci ve o anki TB'nin sıra numarası |
| DL onayları, bit başına | `harq_id`, `tx_seq`: DL süreci ve o iletimin sıra numarası |
| Beklenen girdiler | `Crc`, `Uci` (`tb_ok` ise `RxData` da) |

  - Sonuç yalnızca `handle` ile eşlenir, (`rnti`, `harq_id`) ile eşlenmez. `tb_seq`, süreç yeni TB alınca ve bırakılınca; `tx_seq`, DL sürecinin her iletiminde ve bırakılınca artar.
  - Sıra numarası süreçinkiyle aynıysa sonuç işlenir. Değilse sonuç eskidir: sürece, OLLA'ya, AL'ye ve DTX sayacına yazılmaz, `RxDataEntry`'nin hakkı üstlenilip bırakılır.
  - Kayıt, beklediği her girdi gelince kapanır; başka hiçbir olay onu kapatmaz. `HarqRelease`'den sonra L1, süren çözmeyi ayırır ve `CrcEntry`'sini (`NotProcessed`) sonradan yazar (`phy.md` 6.1). Süreç ise hemen boştur ve aynı `UlTtiRequest`'te yeni TB alabilir: L1 `harq_release`'i PDU'lardan önce işler.
  - Tablo 512 kayıttır. Slot başına en çok 40 PDU (8 PUSCH + 32 PUCCH) ve kayıt ömrü 8 tik (u − 3'ten u + 5'e) olduğundan olağan doluluk ≤ 80'dir (hesap: 9 ardışık slotta en çok 2 UL slotu); kalan, geciken sonuçlar içindir. Boş kayıt yoksa PDU çizelgelenmez, sayaç artar.
  - Kural küçük bir modelle tam tarandı (1 süreç, 6 TB, 4 kayıt, rastgele `HarqRelease`: 55 203 durum): eski sonuç yeni TB'ye yazılmaz, kayıt açık kalmaz. (`rnti`, `harq_id`) ile eşleme aynı taramada eski sonucu yeni TB'ye yazar.
- HARQ-ACK kod kitabı: `dynamic` (Tip 2). DCI sayaç DAI'si 2 bit ([213] 9.1.3, [212] 7.3.1.2.1). Boş sıra için DTX/NACK yazılır.
- PUSCH ve PUCCH aynı slota düşerse UCI, PUSCH'a bindirilir; zamanlayıcı `PuschPdu.uci` alanını doldurur ve DCI 0_1'de UL DAI'yi verir. İzinden sonra o slota yeni onay eklenmez (2.2).

### 2.4 Zamanlayıcı

**Karar:** Slot başına tek geçişli, öncelik sıralı, tam sayı/tablo tabanlı zamanlayıcı. Politika `ISchedulerPolicy` arkasındadır; kaynak ızgarası, HARQ ve DCI kodlaması politikadan bağımsızdır.

DL sırası:

| # | İş | Kaynak ayırma |
|---|---|---|
| 1 | SSB; TRS ve CQI için CSI-RS | SSB: `DlTtiRequest.ssb`. TRS ve periyodik CSI-RS bir kez `ConfigRequest.periodic_csi_rs` ile verilir, `DlTtiRequest`'e konmaz (`phy.md` 2.4). MAC, bu RE'leri açılışta ızgaraya işler ve PDSCH'te `PdschPdu.reserved` ile ayırır |
| 2 | SIB1, diğer SI | Sabit (2.5) |
| 3 | Paging | PO slotunda |
| 4 | RAR | CORESET0 bölgesi |
| 5 | Msg4 | CORESET0 bölgesi |
| 6 | HARQ yeniden iletimi | Aynı TBS; PRB/MCS değişebilir |
| 7 | MAC CE (TA) ve SRB | Yeni veri; DRB'den önce |
| 8 | DRB yeni veri | 2.4.1 sınıf sırası, sınıf içinde politika |

**SSB slotu:** SSB 20 ms'de bir, çift SFN'nin slot 0'ında (`half_frame` = 0), sembol 2–5'tedir. O slotta, SSB'nin kısmen bile değdiği hiçbir ortak RB PDSCH'e verilmez: SIB1, diğer SI, RAR, çağrı, Msg4, yeniden iletim ve veri dahil. Tüm PDSCH'ler tip A'dır; ilk DMRS sembolü (2 veya 3) SSB'nin içindedir ve UE'den DMRS RE'lerinin kapalı RE'lerle çakışması beklenemez ([211] 7.4.1.1.2, [214] 5.1.4; `phy.md` 2.3). L1 kural dışı PDU'yu `InvalidPdu` ile reddeder.

| Konu | Kural |
|---|---|
| Yasak RB'ler | c … c + 19 (k_SSB = 0; 20 RB) veya c … c + 20 (k_SSB > 0; 21 RB); c: 6.1. MAC açılışta ızgarada dolu işaretler (40 slotta bir) |
| Denetim | VRB→PRB eşlemesinden **sonraki** PRB'lerle; serpiştirmeli eşleme kullanılırsa da |
| Tahsis | DL tip 1 bitişiktir: bir PDSCH, SSB'nin yalnız bir yanını alır. Tek UE'ye geniş yan, varsa ikinci UE'ye öteki yan verilir |
| Yeniden iletim | Aynı TBS'nin kalan RB'lerdeki kod oranı 0,95'i aşıyorsa sonraki DL slotuna kalır (karar; 0,95, [214] 5.1.3'ün ilk iletim için verdiği sınırdır) |

**CSI-RS slotu:** CSI-RS RE'leri yalnız C-RNTI ve benzeri RNTI'lerin PDSCH'inde atlanır; SI-, P-, RA- ve TC-RNTI'de UE orada veri bekler ([211] 7.3.1.5). SIB1, SI, çağrı, RAR ve Msg4 bu yüzden CSI-RS slotlarına (çift SFN, slot 11 ve 12) konmaz.

Hız etkisi (hesap; 6.1'deki örnek hücre, tek UE, 256QAM, S = 1, L = 13, 2 DMRS sembolü; TBS [214] 5.1.3.2):

| | SSB'nin altında / üstünde boş RB | SSB slotunda TBS | Kayıp, 20 ms'de bir | DL tepe hızı |
|---|---|---|---|---|
| 20 MHz | 16 / 15 | 50184 → 15624 bit | 34560 bit = 1,7 Mb/s | 73,8 → 72,1 Mb/s |
| 40 MHz | 43 / 42 | 104496 → 42016 bit | 62480 bit = 3,1 Mb/s | 153,9 → 150,7 Mb/s |

UL sırası: Msg3 yeniden iletimi → HARQ yeniden iletimi → SR/SRB (LCG 0) → C-RNTI MAC CE sonrası izin → DRB yeni veri.

**LDPC yükü:** Bir UL slotundaki PUSCH'ların toplam CB sayısı ΣC ≤ `ul_max_cb_per_slot` tutulur. Anahtar hücre yapılandırmasındadır (`cell.ul_max_cb_per_slot`, 1–255), varsayılanı 14'tür (karar): `CpuL1`'in 40 MHz ağır yükte, iki UL slotunda da en kötü tamponla ve 75 µs plan payıyla 8 yinelemeyi sığdırdığı en büyük değer (`phy.md` 5.4, "Kapasite" ve kural 4); aşılırsa L1 yinelemeyi düşürür. Tek UE'nin en büyük TB'si 14 CB olduğundan tepe hız değişmez. Çözücüsü daha yavaş ölçülen arka uçta küçültülür: Orin NX'te gerekirse 8 (`orin-nx.md` 6.2). Zamanlayıcı kodunda sabit sayı yoktur.
- C ([212] 5.2.2): BG1'de A + 24 ≤ 8448 ise 1, değilse ⌈(A + 24) / 8424⌉; BG2'de A ≤ 3824 ise 1, değilse ⌈(A + 24) / 3816⌉. A = TBS, bit. En büyük tek TB (40 MHz, 112648 bit) 14 CB'dir (hesap).
- Önce Msg3 ve yeniden iletimlerin CB'leri toplanır. Yeni TB'ye kalan C_yeni = `ul_max_cb_per_slot` − ΣC'dir; TBS bu sayıya sığana kadar MCS, sonra PRB düşürülür. Sınırı aşan yeniden iletim bir sonraki periyoda kalır. Hiçbir TB sınırdan büyük kurulmadığından slotta tek başına kalan yeniden iletim her zaman sığar.
- `UlTtiRequest.pusch` sırası L1'in çözme sırasıdır: Msg3, UCI taşıyanlar, yeniden iletimler, yeni veri.

**Politika (varsayılan):** 5QI öncelik düzeyine göre sınıflar; aynı sınıfta orantısal adil ölçüt R_anlık / R_ort. R_ort üstel ortalama, zaman sabiti 100 ms (karar). UL'de R_anlık = MCS hızı × min(güç payının yettiği PRB, UE'nin payı); pay = taşıyıcının PRB'leri / UL verisi olan UE sayısı (bölen en çok 8) (karar). Yalnız MCS'e bakılsaydı güçsüz UE'ler slotun 8 PUSCH yerini birkaçar PRB ile doldururdu; gücün yettiği bütün PRB'lere bakılsaydı güçlülerin arasındaki güçsüz UE aç kalırdı. Bedeli: çoğu güçsüz olan dolu hücrede toplam düşer (32 UE'nin 24'ü güçsüzken 8,4 yerine 4,4 Mb/s; benzetim, 20 MHz). GBR ve gecikmeye duyarlı akışlar 2.4.1'dedir.

Tek UE'de (ilk hedef) sınıf seçimi atlanır; tüm serbest PRB'ler tek UE'ye verilir.

**UL izni boyutu:** B = Σ LCG tamponu + RLC/MAC başlık payı − havadaki izinler. SR geldi, BSR yok: Long BSR ve RRC mesajı sığacak en küçük izin 128 bayt (karar). Boşta kalan UL PRB'leri istenmeden de verilir (karar: `ul_proactive_grant`, varsayılan açık); böylece SR → izin beklemesi olmaz. Bu izin en çok 1540 bayttır (1500 baytlık paket + BSR). Son 10 ms'de veri göndermiş, bilinen verisi olmayan, AMBR, MFBR ve varsa bütünlük kovası boş olmayan UE'ye, yalnız öbür izinlerden kalan PRB'den verilir: verisi bilinen UE sırasını veya jetonunu bekler.

**UL PRB paylaşımı** (karar): önce DCI yerleri sırayla ayrılır, PRB'ler yalnız yeri olan UE'lere bölünür. Tersi olsaydı yer bulamayan UE'nin payı ondan öncekilere, acil verisi az olanlara, dönmezdi: SR ve sesle öne geçen küçük izinler 16 UE'li hücrede PRB'lerin %40'ını boş bırakıyordu (benzetim, 20 MHz).

**Kod oransız UL yinelemesi** (karar): kod oranı olmayan MCS ile yinelenen UL TB'si önceki alımla birleştirilir, tek başına 0,95'i aşabilir. Yalnız TB'si duyulmuş veya L1'in son iletimine bakmadığı (`NotProcessed`) UE'de ve ilk iletimin PRB'lerinin en az yarısıyla kullanılır. L1 ilk iletime bakmamışsa PDU yine de `new_data = false` taşır: `true` olsaydı L1 boyu kod oranından hesaplar, bulamaz, `InvalidPdu` verirdi (`phy.md` 2.3); `false` ile kaydı olmayan süreçte kaydı PDU'daki boyla açar (`phy.md` 6.1). İletim `Dtx` ise TB bırakılır: hiç duyulmamış UE'de ilkinde (UE büyük olasılıkla DCI'yı almamıştır), duyulmuş UE'de art arda ikincisinde (UE'nin zamanlayıcısı dolmuş, tamponu boşalmış olabilir; boyu bilemez).

**PRB sınırı:** UL tahsis PHR ile sınırlanır: bildirilen boşluk < 10·log10(M_yeni/M_rapor) + ΔTF ise PRB azaltılır.

**PDCCH:**

| Konu | Karar | Kaynak |
|---|---|---|
| CORESET0 | 48 RB, 1 sembol, 8 CCE | `phy.md` 2.2 |
| UE CORESET'i | id 1, 1 sembol, taşıyıcıdaki tüm tam 6-RB blokları, serpiştirmesiz: 48 RB (8 CCE) / 102 RB (17 CCE) | [213] 10.1: ilk blok CRB 6·⌈N_start/6⌉'da başlar; blok sayısı ⌊(N_start + N_RB)/6⌋ − ⌈N_start/6⌉ (hesap). `offsetToCarrier` = 0 ile N_start = 0. CCE = 6 REG |
| Ortak arama uzayı | id 1 (RA; SIB1'de) ve id 3 (Tip 3; RRCSetup'ta): ikisi de CORESET 0, her slot, sembol 0, AL4 × 1, AL8 × 1. USS'i olan UE, C-RNTI'yi Tip 1 CSS'te aramak zorunda değildir; geri dönüş DCI'sını Tip 3'te bulur. CSS'te Y = 0 olduğundan iki uzayın CCE'leri aynıdır | [213] 10.1 |
| UE arama uzayı | id 2, her slot, AL2 × 2, AL4 × 2, AL8 × 1; DCI 0_1 + 1_1 | — |
| Aday sınırı | 36 aday, 56 örtüşmeyen CCE / slot | [213] Tablo 10.1-2, 10.1-3 |
| Farklı DCI boyu | en çok 4; C-RNTI ile en çok 3 | [212] 7.3.1.0 |
| CCE yeri | Karma işlevi; C-RNTI başlangıçlı | [213] 10.1 |

- İki CORESET aynı sembolde örtüşür. Doluluk CCE değil REG düzeyinde tutulur.
- 20 MHz örnek yapılandırmasında `phys_cell_id` 2'dir (karar): CORESET 0'ın serpiştirmesi PCI kadar kayar ([211] 7.3.2.2), tek PCI'da AL4'lük bir ortak DCI, UE arama uzayının AL2 yerlerinin dördüne de değer, çift PCI'da ikisi boş kalır (hesap).
- Geri dönüş DCI'sı (0_0, 1_0) yalnızca ortak arama uzayındadır. Böylece C-RNTI için 3 DCI boyu oluşur: {0_0 = 1_0}, 0_1, 1_1. UE arama uzayında geri dönüş DCI'sı (`dci_sizes()`'ın `fallback_in_uss` seçeneği) yapılandırılmıyor.
- **DCI 0_0 izni ile HARQ-ACK aynı UL slotunu paylaşmaz** (karar). 0_0'da UL DAI yoktur; UE, PUSCH'a yalnız aldığı DL DCI'lar kadar onay biti koyar ([213] 9.1.3.2). Son DCI'yı kaçırmışsa L1, beklediği bit sayısıyla hiç gönderilmemiş bir ACK okuyabilir ve TB sessizce kaybolur. Bu yüzden UE'nin onayı beklenen slota 0_0 izni (yineleme dahil) verilmez, PUSCH izni verilmiş slota da onay eklenmez (`UlGrid::pusch_free(…, has_ul_dai)`, `PucchAllocator::find_ack()`; `add_pusch()` ilkini yeniden denetler). 0_1 alamayan UE'de (yapılandırma geçişi, kaynak yenileme, yeniden kurma, SRS'siz) TDD periyodunun iki UL slotu ayrılır: izinler UE'nin SR'ının düştüğü slota (8 veya 9; yapılandırması bırakılmış UE'de 9), onaylar ötekine gider; ikisi de her periyotta ilerler. Yinelenen Msg4'ün onayı da SR slotuna düşmediğinden (2.6), SR'a verilen izin onun bitmesini beklemez. RRC mesajına veya SR'a verilen 0_0 izni en çok 30 slot bekler (hesap: 20 + 10; slot başına 7 UE'ye kadar). Dolu tamponlu veride sınır yoktur, sıra PF'dir.
- Ortak arama uzayında 1_0, CORESET0'a (48 RB) göre 28 + 11 = 39 bittir; 0_0 bu boya sıfırla doldurulur (20 MHz'te 8, 40 MHz'te 6 bit) ([212] 7.3.1.0 adım 0). Frekans alanı kesilmez: en küçük CORESET0'da (24 RB) 1_0 37 bit, en geniş BWP'de (275 RB) 0_0 36 bittir (hesap). Kesilseydi `to_riv()` kodlanamayan aralığı reddederdi.
- `dci/` modülü boy hesabını [212] 7.3.1.0 adımlarıyla yapar; boylar UE yapılandırması değişince bir kez hesaplanır.
- DCI'daki zaman alanının gösterdiği liste arama uzayına bağlıdır ([214] Tablo 5.1.2.1.1-1, 6.1.2.1.1-1, 6.1.2.1.1-1A): Tip 0 ortak arama uzayında SI-RNTI ile (SIB1) varsayılan tablo A (alan 0 = satır 1); CORESET0'daki öbür ortak arama uzaylarında 1_0 ve 0_0 için, C-RNTI ile de, SIB1'deki liste (`CellConfig.pdsch_alloc`, `pusch_alloc`); 1_1 ve 0_1 için `UeL2Config`'in listeleri.
- `txConfig = codebook` yalnızca `UeL2Config.srs.enabled` iken kodlanır; `srs.enabled = false` iken DCI 0_1 kullanılamaz ([214] 6.1.1).

**Yapılandırma geçişi:** RRC'nin L1/L2'yi değiştirdiği her yordamda, `…Complete` alınana kadar UE yalnızca geri dönüş DCI'sı ile çizelgelenir. Bu DCI'ların boyu UE'ye özel yapılandırmaya bağlı değildir. Geçiş `AddUe` veya `ReconfigureUe` ile başlar, `ActivateConfig` ile biter (10.3).

**PDSCH/PUSCH parametreleri:**

| | DCI 1_0 / 0_0, RAR, SI, paging | DCI 1_1 / 0_1 |
|---|---|---|
| MCS tablosu | 1 (64QAM) | DL: yetenek varsa 2 (256QAM); UL: `pusch-256QAM` varsa 2 |
| DMRS | pos2 (`phy.md` 2.3, 3.3) | pos1 |
| Frekans | Tip 1 | DL tip 1; UL tip 1 |
| VRB→PRB | serpiştirmesiz | serpiştirmesiz |
| PUSCH frekans atlaması | yok: 0_0 bayrağı ve RAR izninin atlama biti 0 | yok: `frequencyHopping` yapılandırılmaz, alan 0 bit (karar) |

- 256QAM DL, FR1'de sinyalleşmeli zorunlu yetenektir; UL'de isteğe bağlıdır ([306] 4.2.7). Yetenek alınmadan 64QAM tablosu kullanılır.
- DCI 0_1 için `txConfig = codebook` ve 1 portlu SRS kaynağı yapılandırılır (`phy.md` 3.3). SRS kaynağı 2.13'tedir; L1 işlemez, MAC o sembolü boş bırakır.
- TBS: [214] 5.1.3.2 adım 1–4, N_oh = 0: RRC `xOverhead`'i ne `PDSCH-ServingCellConfig`'te ne `PUSCH-ServingCellConfig`'te yapılandırır (karar; `phy.md` 2.3). Açılışta (MCS tablosu, MCS, PRB, sembol sayısı, DMRS) → TBS tablosu üretilir. SI-RNTI ile TBS ≤ 2976 bit.
- **LBRM** (`tbs_lbrm_bytes`; iş bölümü `phy.md` 4.1): TBS_LBRM, [214] 5.1.3.2 ile şu girdilerden hesaplanır ([212] 5.4.2.1): v = 1, R = 948/1024, N_RE = 156·n_PRB,LBRM, Q_m = 8 (UE'ye `qam256` tablosu yapılandırılmışsa) veya 6.

| n_PRB,LBRM ([212] Tablo 5.4.2.1-1) | Q_m = 6 | Q_m = 8 |
|---|---|---|
| 66 (20 MHz, 51 PRB) | 57376 bit = 7172 bayt | 75792 bit = 9474 bayt |
| 107 (40 MHz, 106 PRB) | 92200 bit = 11525 bayt | 122976 bit = 15372 bayt |

  Değerler hesaptır. DL'de `PDSCH-ServingCellConfig.maxMIMO-Layers = 1`, RRCSetup'ta verilir; verilmezse katman sayısı UE yeteneğinden alınır ([212] 5.4.2.1) ve iki taraf farklı N_ref kullanır. RRCSetup'tan önceki TB'lerde (SI, RAR, Msg4) sınır etkisizdir: TBS ≤ 2976 bit için kodlanmış bit N < N_ref (hesap: BG2'de 5·(2976 + 24) = 15000 < 1,5·57376 = 86064). UL'de `rateMatching` yapılandırılmaz; `tbs_lbrm_bytes = 0`.

40 MHz, tam slot, 256QAM: TBS 104496 bit = 13062 bayt (hesap, `phy.md` 1.5 ile aynı). Özel slot (5 PDSCH sembolü) dahil DL tepe: (7·104496 + 37896) / 5 ms = 153,9 Mb/s; 20 MHz: 73,8 Mb/s (hesap). SSB slotunun kaybı düşülmemiştir (yukarıda).

#### 2.4.1 QoS sınıfları ve GBR

Akış nitelikleri NGAP `QosFlowLevelQosParameters`'tan gelir ([413] 9.3.1.12). Standart 5QI değerleri tablodan alınır; NGAP'te öncelik düzeyi de geldiyse o kullanılır ([23501] 5.7.3.3).

| 5QI | Kaynak | Öncelik | PDB | AN PDB | PER | Kullanım |
|---|---|---|---|---|---|---|
| 1 | GBR | 20 | 100 ms | 80 ms | 10⁻² | Ses |
| 2 | GBR | 40 | 150 ms | 130 ms | 10⁻³ | Görüntü |
| 5 | Non-GBR | 10 | 100 ms | 80 ms | 10⁻⁶ | IMS sinyalleşmesi |
| 6, 8, 9 | Non-GBR | 60, 80, 90 | 300 ms | 280 ms | 10⁻⁶ | Veri |

Kaynak: [23501] Tablo 5.7.4-1. AN PDB = PDB − 20 ms (hesap; CN PDB 20 ms, aynı tablo NOTE 13). Diğer standart 5QI'ler aynı tabloya eklenir; dinamik 5QI, [413] 9.3.1.18 alanlarıyla kurulur.

CN PDB, bu tabloda olmayan 5QI'lerde:
- Standart 5QI: aynı tablonun notları; 65, 69, 70'te 10 ms (NOTE 7), 84'te 5 ms (NOTE 6), 80, 85, 86'da 2 ms (NOTE 5), 82, 83 ve 87–90'da 1 ms (NOTE 4), ötekilerde 20 ms (NOTE 13). 5QI 74'ün böyle bir notu yoktur; PDB'si aynı olan 5QI 76 gibi 20 ms alınır (karar).
- Dinamik 5QI: değeri ağ belirler ([23501] 5.7.3.4 NOTE 2). 20 ms, `delay-critical` akışta 1 ms (karar).
- CN PDB'nin tamamını tükettiği akışta AN PDB 1 ms'dir (karar).

**Ses sınırları** (karar): paketlerin %98'i DL ≤ 21 ms, UL ≤ 25 ms, hepsi ≤ 80 ms; aynı UE'de dolu tampon varken de. Verisi bilinen UE'nin SR'ı bu yüzden A sınıfıdır: UE onu ya öncekilerden öncelikli veri gelince ya `retxBSR-Timer` dolunca gönderir ([321] 5.4.5).

DL ve UL yeni veri sırası:

| Sınıf | Koşul | Sınıf içi sıra |
|---|---|---|
| A | SRB; UL'de SR, UE'nin verisi bilinse de, en az 128 bayt | SRB1, SRB2, SR |
| B | 5QI 1 (ses), kuyruğunda paket varken; kuyruk başı bekleme > AN PDB/2 olup GFBR'nin altında kalan GBR; aynı beklemede 5QI 5 | Öncelik düzeyi ([23501] Tablo 5.7.4-1), sonra bekleme / AN PDB azalan |
| C | GFBR'nin altında kalan GBR; 5QI 5 | Öncelik düzeyi |
| D | GFBR ile MFBR arasındaki GBR; diğer non-GBR | Öncelik düzeyi, sonra orantısal adil |

- **Ses neden hep B'de** (karar): kovası dolu bir görüntü akışı kuyruk biriktirince saniyelerce B'de kalır. Ses C'de beklese ancak AN PDB/2'yi, 40 ms'yi geçince öne geçerdi (benzetimde DL %98'i 42–48 ms, B'de 10,5 ms). B'de 20 olan öncelik düzeyi onu 40 olan görüntünün önüne koyar; sesi yalnız MFBR'si sınırlar.
- **GFBR/MFBR ölçümü:** akış başına iki jeton kovası; hız GFBR ve MFBR, derinlik hız · ortalama penceresi (2000 ms, [23501] Tablo 5.7.4-1). GFBR kovası doluysa akış C sınıfındadır; MFBR kovası boşsa çizelgelenmez. MFBR'yi DL ve UL'de RAN uygular ([23501] 5.7.1.8).
- **Porsiyon** (karar): AMBR, MFBR veya bütünlük jetonu min(bekleyen veri, sınır × 10 ms) olana kadar o veri sıraya girmez. Ortalama penceresi 20 ms'den kısa olan akışta beklenmez: kovası iki porsiyon tutmaz, beklerken taşar ve akış hızını tutamaz. Sınırındaki UE'nin ortalaması düşüktür, sırada öne geçer; her slotun birkaç on baytıyla girseydi her slotta bir DCI alırdı: 20 MHz'te 1 Mb/s sınırlı 8 UE, sınırsız 4 UE'nin DL'ini 51'den 9 Mb/s'e indiriyordu (benzetim). UL'de jeton veri gelince düştüğünden havadaki izinler de sayılır.
- **UE-AMBR:** RAN'ın uyguladığı sınır = min(Σ Session-AMBR (kullanıcı düzlemi etkin oturumlar), AMF'nin verdiği UE-AMBR) ([23501] 5.7.2.6). Yön başına ayrı hesaplanır; oturum eklenince, değişince veya bırakılınca yenilenir. Yalnızca non-GBR akışların toplamına uygulanır; GBR sayılmaz. Ölçüm penceresi 2000 ms'dir: standart değer Session-AMBR için 2 s'dir ([24501] 6.2.5.1.2), UE-AMBR için aynıdır ([23501] 5.7.2.6 NOTE). UL'de izin boyutu bu kovayla sınırlanır.
- **DL bekleme süresi:** `RlcSdu.arrival_us`'ten hesaplanır. UL'de bekleme görülmez; SR/BSR geliş zamanı kullanılır.
- **UL GBR izni:** GFBR_UL > 0 olan her akışa, veri beklenen sürede SR beklemeden izin verilir: her 20 ms'de bir, GFBR_UL · 20 ms + başlık payı kadar (karar; 20 ms ses kodlayıcısının paket aralığıdır, `ims.md` farklı aralık verirse oradan alınır). Peş peşe 3 izin yalnızca dolgu taşırsa izin kesilir, SR ile yeniden başlar.
- **Sessizlikten dönüş:** SR → izin → PUSCH en çok 5 + 5 ms (hesap: SR periyodu 10 slot, 2.2'deki en erken izin), AN PDB'nin içindedir.
- **Kabul denetimi** (CP, NGAP kurma/değiştirme sırasında): yön başına ρ = Σ GFBR_i / R_i; R_i = UE i'nin tüm PRB'lerle o anki MCS'teki hızı (`L2Event::LinkRate`). ρ > 0,7 (karar) ise akış reddedilir: `radio-resources-not-available`. Akışın ARP'si ön alma yetkisi veriyorsa ve ön alınabilir düşük öncelikli GBR akış varsa o akış `release-due-to-pre-emption` ile bırakılır ([413] 9.3.1.19).
- **Bildirim denetimi:** NGAP'te istendiyse; GFBR, AN PDB **veya PER**'den biri bir ortalama penceresi boyunca tutmazsa `not fulfilled`, üçü de iki pencere boyunca tutarsa `fulfilled` bildirilir ([23501] 5.7.2.4, [413] 8.2.4). PER ölçümü: DL'de atılan veya 4 iletimde teslim edilemeyen SDU oranı, UL'de PDCP SN boşluğu oranı. UL verisi olmayan pencere PER kararını değiştirmez ve art arda sayılan iki pencereyi bozmaz. SLOT `GbrNotFulfilled`/`GbrFulfilled`, UP `UlPerNotFulfilled`/`UlPerFulfilled` bildirir; CP ikisini birleştirir. Akış bırakılmaz.
- **HARQ:** ses de 4 iletim kullanır; en kötü DL gecikmesi 3 · 7 = 21 ms (hesap; 2.3) < 80 ms. İstisna: yalnız UL'de sürekli verisi olan UE'de en çok 8 iletim, 7 · 7 = 49 ms (hesap; 2.3'teki kanıt kuralı). Ayrı BLER hedefi gerekmez: hedef ilk iletim içindir, artık kayıp yeniden iletimlerle düşer.
- SPS ve configured grant kullanılmaz (karar): dinamik izin gecikme sınırını tutar ve PDCCH tek hücrede dar boğaz değildir.

Akış değişince GBR denetimi yeniden başlar (3 pencere); DRB değişince sonuç yeni DRB'ye aktarılır.

GBR hızları RLC ve PDCP başlıkları hariç, SDU yüküyle sayılır. `LinkRate` UL'de bütün taşıyıcıyı sayar; oysa PUSCH'a 51 PRB'nin 43'ü, bir slotta 31'i kalır: kabul denetimi UL'de iyimserdir.

### 2.5 Sistem bilgisi ve paging

| Öğe | Yerleşim | Kaynak |
|---|---|---|
| MIB | Her 20 ms SSB; içerik periyodu 80 ms | [331] 5.2.1 |
| SIB1 | n0 = 0, çift SFN; `searchSpaceZero` = 0 (O = 0, M = 1, ilk sembol 0). DCI ve PDSCH slot 1'de (n0 + 1) | [213] 13, Tablo 13-11 |
| SIB1 tekrarı | 20 ms | [331] 5.2.1 |
| Paging | `searchSpaceZero` ile aynı anlar; Ns = 1, N = T/2, PF_offset = 0 | [304] 7.1, [331] `nAndPagingFrameOffset` |

- SIB1'in slot 1'de olmasının nedeni: SI-RNTI'li PDSCH, SSB RE'leriyle çakışamaz ([214] 5.1.4) ve slot 0'da SSB vardır. UE, n0 ve n0 + 1'i izler ([213] 13).
- PF: (SFN + PF_offset) mod T = (T div N)·(UE_ID mod N); i_s = ⌊UE_ID/N⌋ mod Ns; UE_ID = 5G-S-TMSI mod 1024 ([304] 7.1).
- `defaultPagingCycle` = rf128 (1,28 s) (karar). NGAP PAGING'de UE'ye özgü DRX gelirse T = min(ikisi) ([304] 7.1).
- Paging kaydı aynı PO için CP'de birleştirilir; bir PO'da en çok 32 kayıt (`maxNrofPageRec`, [331] 6.4). CP, PF'den 2 çerçeve önce mesajı kodlar ve `Page {sfn = PF}` ile verir (karar; zaman `SlotClock`'tan). PF'si geçmiş `Page` atılır, sayaç artar.
- **MIB:** L2 tek BCCH-BCH iletisi (24 bit) kodlar, `systemFrameNumber` = 0 bırakır; SFN'nin 10 bitini L1 yazar (`phy.md` 2.1). İleti `ConfigRequest.ssb.mib` ve `SsbPdu.mib` ile verilir, yalnızca içeriği değişince yeniden kodlanır.
- MIB ve SIB1 açılışta kodlanır; slot yolunda ASN.1 çalışmaz.

### 2.6 Rastgele erişim

4 adımlı, çekişmeli RA. 2 adımlı RA, çekişmesiz RA ve SUL yoktur.

| Adım | İşlem | Kaynak |
|---|---|---|
| Msg1 | Format A2, `prach-ConfigurationIndex` 100, slot 19, sembol 9–12 (`phy.md` 3.2). RA-RNTI = 1 + s_id + 14·t_id + 14·80·f_id + 14·80·8·ul_carrier_id = 1 + 9 + 14·19 = 276 | [321] 5.1.3 |
| Msg2 | RAR; DCI 1_0, RA-RNTI, Tip 1 CSS. Pencere `sl20` = 10 ms (en çok 10 ms) | [213] 8.2, [331] `ra-ResponseWindow` |
| Msg3 | UL-CCCH (RRCSetupRequest / RRCReestablishmentRequest) veya C-RNTI MAC CE | [213] 8.3 |
| Msg4 | UE Contention Resolution Identity MAC CE + DL-CCCH; DCI 1_0, TC-RNTI | [321] 5.1.5, [213] 8.4 |

MAC RAR, 7 oktet: R(1) · TA(12) · UL izni(27) · TC-RNTI(16) ([321] 6.2.3). Alt başlık: E/T/RAPID(6) veya E/T/R/R/BI(4) ([321] 6.2.2).

RAR UL izni, 27 bit ([213] Tablo 8.2-1): atlama 1 · frekans 14 · zaman 4 · MCS 4 · TPC 3 · CSI isteği 1.

Zaman çizelgesi (hesap; PRACH sonucu en geç tik u + 2, `phy.md` 5.1; L = 2): PRACH çerçeve k slot 19 → tik çerçeve k+1 slot 1 → RAR slot 4 → Msg3 slot 8 veya 9 (K2 = 1 veya 2). Slot 8'deki Msg3'ün sonucu tik 10'da gelirse Msg4 slot 13, ACK slot 18; `pusch_due`'da (tik 13) gelirse Msg4 slot 16, ACK slot 19. Alma gecikmeleri `platform.md` 2.6'dadır.

Kararlar:
- **Msg3 izni tam 7 bayttır:** 48 bit CCCH + 1 oktet alt başlık. 2 PRB, MCS 0 (hesap: 132 RE/PRB, N_info = 2·132·2·120/1024 = 61,9 → TBS 56 bit). Daha büyük izin verilmez: C-RNTI MAC CE'den (3 bayt) sonra kalan 4 bayta SRB bölütü (en az 2 + 2 + 1 = 5 bayt) sığmaz; 9.5'teki anahtar güvenliği buna dayanır.
- Msg3 yeniden iletimi DCI 0_0 + TC-RNTI ([213] 8.3). **Erişimi RA kendi sınırıyla bitirir** (karar); HARQ süreci `Dtx`'te hiç vazgeçmez, çünkü `Dtx` iletim sayısına yazılmaz (2.3):
  - Msg3 en çok 4 kez iletilir; `Dtx` ve `NotProcessed` alanlar da sayılır. UE'nin `ra-ContentionResolutionTimer`'ı önce dolarsa erişim o anda biter. Bu sınır için RRC parametresi yoktur ([331] `RACH-ConfigCommon`).
  - Hiç duyulmamış Msg3 `Dtx` alırsa yinelenmez: öndizi yanlış algılanmıştır veya UE RAR'ı almamıştır ve TC-RNTI'yi dinlemez. Yineleme, ortak arama uzayının slottaki tek DCI'sını (2.4) boşa harcardı. Önceden duyulmuş veya L1'in bakmadığı (`NotProcessed`) Msg3 yinelenir.
  - Erişim bitince süreç `HarqRelease` ile bırakılır, TC-RNTI FIFO'ya döner.
  - RA'nın ortak DCI'larının DL slotlarındaki payı (benzetim, `tests/ran/ra`; DL ve özel slotlar, çerçevede 16): PRACH oluşumlarının %0,1'inde yanlış öndizi varken %0,008; her oluşumda 1–8 yanlış öndizi varken %6,3; 64'ünün hepsi yanlışken %25.
  - RA'nın hiçbir DCI'sı, bir UL slotuna izin verebilen son DL slotunda o izin için tutulan PRB'leri almaz (2.1, adım 6; karar): önce AL8, o değiyorsa AL4 denenir, o da değiyorsa sonraki slot beklenir. Ortak arama uzayının AL8 adayı 20 MHz'te CORESET'in tamamıdır; kural olmasaydı öndizi seli altında UL slotlarının %47,5'i izin alırdı, kuralla %100'ü alır (benzetim, `tests/ran/ra`, 64 yanlış öndizi). Yayının buna ihtiyacı yoktur: SIB1 ve çağrı slot 0 ve 1'dedir, diğer SI penceresinin boş ilk slotuna konur; son izin slotları TDD periyodunun 6. ve 7. slotudur (2.2).
- `ra-ContentionResolutionTimer` = sf64. CP'nin RRCSetup'ı 5 ms içinde üretmesi beklenir (hedef); Msg4 bu yanıtla birlikte tek MAC PDU'da gider.
- **Msg4'ün onayı kaybolursa** (karar). Msg4, onayı gelene kadar yinelenir ve onay ortak PUCCH kaynağında beklenir (2.13). UE, RRCSetup'ı en geç 10 ms'de uygular ([331] Tablo 12.1-1) ve ondan sonraki onayını kendi kaynağından gönderir ([213] 9.2.1); o slota düşen SR'ı da aynı PUCCH'e katar ([213] 9.2.5.1). gNB orada dinlemez: her yinelemenin onayı UE'nin SR slotuna düşseydi gNB onayı da SR'ı da hiç duymaz, erişim zamanlayıcı dolana kadar sürerdi. Bu yüzden RRCSetup taşıyan ilk Msg4'ten 10 ms sonra:
  - Msg4'ün onayı, UE'nin SR veya CSI anı olan UL slotuna verilmez; yineleme, onayı başka slota düşen DL slotuna kayar. Yineleme hızı değişmez: TDD periyodunda iki UL slotu vardır, UE'nin SR ve CSI anları bunların hep aynı birindedir (2.13). SR her periyotta dinlenir; ona verilen izinle gelen `tb_ok` PUSCH, Msg4'ün alındığını gösterir ve çekişmeyi kapatır. Onayı 1–5 kez kaybolan UE'de (benzetim, `tests/ran/ra`) SR, 10 ms'lik andan en çok 5 slot sonra duyulur; erişim en çok 17 slotta, PUSCH'un düşeceği slotta UE'nin CSI anı varsa (o slota izin verilmez) 26 slotta = 13 ms biter.
  - PRI, hem ortak kaynağı hem UE'nin küme 0'ında gösterdiği kaynağı boş olanlardan seçilir ve ikisi de ızgarada tutulur. Yalnız ortak olan dinlenir. Tutulmasaydı UE'nin onayı, aynı PUCCH grubunda (2.13) DL verisi olan UE'ninkiyle çakışırdı: slot başına 4 DL DCI'sında 6 ve daha çok UE varken yinelemelerin %66–91'inde (benzetim, `tests/ran/ra`; 5 UE'ye kadar 0).
  - Yeniden kurmada kural yoktur: RRCReestablishment PUCCH kaynağı vermez, UE hep ortak kaynağı kullanır (6.5).
- UE'ye PUSCH izni verilmiş UL slotuna Msg4 onayı getirilmez ([213] 9).
- SR kaynağı olmayan UE'ye, Msg4'ünün onayı beklenirken veya bağlantısı kopukken C-RNTI ile UL izni verilmez.
- Msg3'te C-RNTI MAC CE varsa: TC-RNTI bırakılır; çekişme, C-RNTI'ye yeni iletim için UL izni veren PDCCH ile çözülür ([321] 5.1.5). RAR izniyle gönderilen Msg3, UE'nin UL HARQ süreci 0'ının tamponuna yazılır ([321] 5.4.2.1); eski TB'nin yinelenmesi istenseydi UE, Msg3'ü yeniden gönderirdi. Bu yüzden Msg3 yanıtlanırken C-RNTI'nin yalnız UL süreç 0'ı `HarqRelease` ile bırakılır, NDI'si saklanır; öbür süreçler sürer. Bırakılan TB'nin DCI'sını UE almamış olabilir; o zaman çevrilen NDI, UE'dekiyle aynıdır ve UE izni Msg3'ün yinelenmesi sayar. Bunun için çekişmeyi çözen izin, boşta başka süreç varken süreç 0'da verilmez; süreç 0 şüpheliyse ilk TB'si de tek kez iletilir, alınamazsa yerine NDI'si yine çevrilmiş yeni TB konur (2.3, kural 2). UE'nin TA durumu, `timeAlignmentTimer`'ı dolmuşsa RAR'dan yeniden kurulur; sürüyorsa UE, RAR'daki TA'yı yok sayar ([321] 5.2). Zamanlayıcı RAR ile Msg3 arasında da dolabildiğinden ve gNB bunu göremediğinden, yanıtlanan her C-RNTI CE'li Msg3'ten sonra ilk DL TB'si TA komutu taşır (2.10). Bekleyen SR silinir. `RandomAccess::on_msg3()` (içinde `release_ul(0)`), `Scheduler::on_random_access()`'ten önce çağrılır.
- RNTI ayırma: RA-RNTI en büyük değeri 1 + 13 + 14·79 + 14·80·7 + 14·80·8 = 17920 (hesap). C-RNTI/TC-RNTI kümesi 17921…65519 (0x4601…0xFFEF); çakışma olmaz. Sınırlar [321] Tablo 7.1-1 içindedir. Küme ikiye ayrılır, çünkü anahtar yenilemenin yeni C-RNTI'si SLOT'un haberi olmadan RRC mesajına yazılır (9.5, adım 1):

  | Aralık | Dağıtan | FIFO'ya dönüşü |
  |---|---|---|
  | 0x4601…0xEFFF: TC-RNTI; UE'ye bağlanınca C-RNTI'si olur | SLOT | SLOT'un FIFO'suna: `RemoveUe`, RRCReject onayı, C-RNTI değişimi veya çekişme süresinin dolması. Süre, CP `UlCcch`'yi işlerken dolmuş olabilir: sonra gelen `AddUe` veya `QuiesceBearers` TC-RNTI'yi FIFO'dan geri alır (karar). FIFO 43 519 değer uzunluğunda olduğundan (hesap: 0xEFFF − 0x4601 + 1) o arada başka UE'ye verilmiş olamaz |
  | 0xF000…0xFFEF: yenilemenin C-RNTI'si (4080 değer) | CP | CP'nin FIFO'suna; SLOT'unkine hiç girmez. CP geri koyar: UE başka C-RNTI'ye geçtiyse veya yenileme iptal olduysa `ul_srb` engelinde, UE silindiyse etkin yapılandırmanın `ConfigReleased`'ında. O anda UE'nin tuttuklarının hepsi döner: etkin, bekleyen ve engeli okunmamış eski C-RNTI |

  Bırakılan RNTI en geç yeniden kullanılır (FIFO). SLOT, engeli ve `ConfigReleased`'ı yazmadan önce eski C-RNTI'nin `HarqRelease`'ini sıraya koyar. 32 UE aynı anda en çok 64 yenileme C-RNTI'si tutar (etkin + bekleyen); bir değer en az 4016 yenileme sonra geri gelir (hesap: 4080 − 64), `HarqRelease` ise birkaç slotta gider.
- UL slotunda en çok 4 Msg3 bulunur (karar). Bir oluşumun yanıtsız öndizisi kaldıkça her RAR PDU'su BI taşır: CP'ninki, yoksa indeks 6 (80 ms, [321] Tablo 7.2-1). BI'siz her RAR PDU'su, UE'nin `PREAMBLE_BACKOFF`'unu 0'a çeker ([321] 5.1.4).
- Aşırı yükte RAR'a BI eklenir. **Kabul ile RA ayrıdır** (karar): UE sınırı dolduğunda, radyo bozulmuşken (`IRrc::set_admission(false)`, `platform.md` 1.3) veya AMF aşırı yük bildirdiğinde RA açık kalır; RRC yalnızca RRCSetupRequest'i `RRCReject` (`waitTime`) ile yanıtlar, RRCReestablishmentRequest'i işler. Bağlı UE de RA'ya muhtaçtır. RA yalnızca AMF yokken kapatılır (`ra_enabled = false`); ilk `SetAdmission`'a kadar kapalıdır, Stop ve Start ayarı değiştirmez.
- **Bağlı UE'nin RA'sı ve kaynak yenileme.** `sr-TransMax` aşılınca ([321] 5.4.4) veya `timeAlignmentTimer` dolunca ([321] 5.2) UE; SR, periyodik CSI ve SRS kaynaklarını bırakır ([331] 5.3.12). RA bunları geri getirmez. gNB hangi nedenin geçerli olduğunu göremez; bu yüzden hücre içi handover dışındaki her C-RNTI CE'li RA'da kaynaklar bırakılmış sayılır (handover'da yeni C-RNTI ile gelen Msg3, yinelense de, bu yola girmez, 9.5; bağlantısı kopmuş UE'de önce `RadioLinkRecovered` yazılır veya Msg3 yanıtsız kalır, 2.12):
  1. SLOT, SR/CSI/SRS kaynaklarını ve PUCCH ızgarasındaki yerlerini "etkin değil" yapar, CP'ye `UlResourcesLost` gönderir.
  2. CP, saklı CellGroupConfig'ten bu üç öğeyi çıkarır ve aynı kaynakları RRCReconfiguration ile yeniden ekler: `schedulingRequestResourceToAddModList`, CSI raporunun `pucch-CSI-ResourceList`'i, `srs-ResourceToAddModList`.
  3. Complete'e kadar UE yalnızca geri dönüş DCI'sıyla çizelgelenir (2.4): SRS kaynağı olmadan DCI 0_1 kullanılamaz (`phy.md` 3.3). HARQ-ACK kaynak kümeleri bırakılmaz, DL sürer. SR olmadığından UL için `ul_proactive_grant` bu UE'de zorunlu açılır.

### 2.7 MAC PDU

- Alt başlık: R/F/LCID(6)/L(8 veya 16). F = 0: L 8 bit. Sabit boylu CE, dolgu ve UL CCCH alt başlığı L taşımaz ([321] 6.1.2). 256 bayttan kısa SDU ve değişken boylu CE'de F = 0, diğerlerinde F = 1 yazılır ([321] 6.2.1); alıcı, kısa SDU'da F = 1'i de kabul eder.
- DL'de MAC CE'ler SDU'lardan önce; UL'de SDU'lardan sonra, dolgudan önce gelir ([321] 6.1.2).

| Yön | LCID | İçerik |
|---|---|---|
| DL | 0 | CCCH |
| DL | 1–32 | DCCH/DTCH |
| DL | 61 | Timing Advance Command |
| DL | 62 | UE Contention Resolution Identity |
| DL | 63 | Dolgu |
| UL | 52 | CCCH, 48 bit |
| UL | 0 | CCCH1, 64 bit |
| UL | 57 | Single Entry PHR |
| UL | 58 | C-RNTI |
| UL | 59, 60 | Short / Long Truncated BSR |
| UL | 61, 62 | Short / Long BSR |
| UL | 63 | Dolgu |

Kaynak: [321] Tablo 6.2.1-1, 6.2.1-2. RedCap CCCH LCID'leri (35, 36) çözülür ve UE reddedilir.

UL çözümleme hatası, UE için [321] 5.13'teki ayrımla (karar):
- LCID ayrılmış veya desteklenmiyor, L taşıyor: o alt PDU ve PDU'nun kalanı atılır.
- LCID yapılandırılmamış (yeni silinmiş DRB dahil): yalnızca o alt PDU atlanır, kalanı işlenir.

İkisinde de sayaç artar; UE bağlamı bozulmaz.

**Alt PDU sınırı:** Bir UL PDU'dan en çok 32 + ⌊bayt/32⌋ alt PDU okunur; kalanı atılır, sayaç artar (karar). Dolgu sayılmaz. Gerekçe (hesap): sınır olmasaydı bozuk bir UE, en büyük TB'ye (14081 bayt) 2 baytlık 7040 boş SDU koyup `ran-slot`'un süresini tüketebilirdi (11). Sınırla tek TB'de 472, slotu paylaşan 8 PUSCH'ta en çok 8·32 + ⌊14081/32⌋ = 696 alt PDU işlenir. Gerçek trafik sınıra değmez: en küçük UDP paketi (28 bayt) RLC AM ve 18 bit PDCP SN ile 37, RLC UM ve 12 bit PDCP SN ile SDAP başlığı olmadan 33 baytlık alt PDU'dur, ikisi de 32'den büyüktür. Baştaki 32, STATUS PDU'ları (en çok 18 kanal), CE'ler ve ROHC'li kısa ses paketleri içindir.

DL mantıksal kanal seçimi: CE → SRB1 → SRB2 → DRB'ler (öncelik, sonra jeton kovası). UE tarafındaki LCP parametreleri ([321] 5.4.3.1: `priority`, `prioritisedBitRate`, `bucketSizeDuration`) RRC ile verilir.

### 2.8 BSR, SR, PHR

| Konu | İşlem | Kaynak |
|---|---|---|
| LCG | 0: SRB, 1: 5QI 5, 2: 5QI 1, 3: 5QI 2, 4: diğer non-GBR, 5–7: boş (karar) | en çok 8 LCG |
| Short BSR | LCG 3 bit + boy 5 bit | [321] Tablo 6.1.3.1-1 |
| Long BSR | 8 bit eşlem + LCG başına 8 bit. İndeks 254 = > 81338368 bayt; 255 ayrılmış, alınırsa BSR yok sayılır ve sayaç artar | [321] Tablo 6.1.3.1-2 |
| Long Truncated BSR | Boylar, verisi olan LCG'lerden en öncelikli mantıksal kanalı en yüksek olanlara aittir (o kanalda veri olmasa da); eşitlikte küçük LCG kimliği öndedir. Boylar artan LCG sırasıyla yazılır; boyu gelmeyen LCG'nin eski tahmini korunur | [321] 5.4.5, 6.1.3.1 |
| Boy değeri | RLC ve MAC başlıklarını içermez; MAC pay ekler | [321] 6.1.3.1 |
| Tablo değeri | Aralığın üst sınırı kullanılır; "daha büyük" indeksi (5 bitte 31, 8 bitte 254) → 1 slotluk azami TB | karar |
| Zamanlayıcılar | `periodicBSR-Timer` sf10, `retxBSR-Timer` sf80 | [331] 9.2.2 ile aynı |
| SR | PUCCH F0, periyot `sl10`, ofset 8 veya 9 (2.13); `sr-TransMax` n64; aşılırsa 2.6 | [321] 5.4.4 |
| PHR | `phr-PeriodicTimer` sf100, `phr-ProhibitTimer` sf20, `dB3` | [321] 5.4.6 |
| PHR CE | 2 oktet: P, R, PH(6) + R(2), PCMAX(6) | [321] 6.1.3.8 |

Alınan her MAC SDU, ilgili LCG'nin tahmini tamponundan düşülür; yeni BSR değeri mutlak olarak yazar.

### 2.9 Bağlantı uyarlaması ve güç

- **DL:** periyodik CQI (PUCCH F2, geniş bant, `cqi-Table` MCS tablosuyla eşleşik; [214] Tablo 5.2.2.1-2/-3) → SINR → MCS. CQI tanımındaki hedef BLER 0,1'dir ([214] 5.2.2.1).
- **OLLA:** Δ, ilk iletim sonucuna göre güncellenir: ACK: Δ += s·p/(1−p); NACK: Δ −= s. p = 0,1, s = 0,5 dB (karar). Dengede NACK oranı p olur (hesap: (1−p)·s·p/(1−p) = p·s). Yeniden iletim, `Dtx` ve `NotProcessed` OLLA'ya girmez. Bağlantının MCS'inden düşük MCS ile giden TB'nin ACK'i sayılmaz, NACK'i sayılır. SINR + Δ, en düşük MCS'in gereğinin 3 dB altı ile en yüksek MCS'in gereğinin 1 dB üstü arasında kalır. MAC sıfırlanınca taban en çok 0 dB, Δ 0 olur (daha düşük bilinen değer kalır): yeniden kurmada CSI kaynakları bırakılır, UE'nin yeni yerini NACK'ten başka gösteren yoktur. C-RNTI CE'li rastgele erişimden sonra da taban en çok 0 dB'dir; Δ yalnız UE'nin CQI'si sürmüyorsa sıfırlanır (karar: CQI sürerken Δ o UE'nin raporlama hatasıdır ve yeni yerde de geçerlidir).
- **PDCCH düzeyi (AL)** (karar): taban düzey, SINR + Δ'nın yettiği en küçük düzeydir (2, 4, 8). `Dtx`, düzeyi tabanın en çok bir kademe üstüne çıkarır; yükseltilen düzey CORESET'in yarısını aşmaz, taban daha büyükse taban kullanılır. Yarı sınırı ötekilerin payını korur; o slotta DCI bekleyen başka UE yoksa uygulanmaz. Art arda 40 duyulan sonuç yükseltmeyi kaldırır. `Dtx`'in çoğu AL ile ilgisizdir (duyulmayan PUCCH de `Dtx`'tir); sınırsız tırmanma 20 MHz'te %5 kayıpta DL hızının üçte birini alırdı (benzetim). İlk CQI'den önce taban bir tahmindir; o zaman yarı sınırı uygulanmaz.
- **UL:** `CrcEntry.sinr_db` süzülür; aynı OLLA, `pusch.state = Present`, `deadline_hit = false` olan ve `PoolExhausted` bildirilmeyen ilk iletimlerin `tb_ok` değeriyle çalışır. Uzun suskunluktan sonra (> 200 ms) MCS bir kademe düşürülür (karar).
- **Güç:** PUSCH için TPC, PRB başına süzülmüş SINR'ı (ΔTF çıkarılmış) bir aralıkta tutar. Üst uç, en yüksek MCS'in gereği + 1 dB. Alt uç, P0'ın verdiği SINR (15,4 dB); UE'nin gücü kendi payına o SINR ile yetmiyorsa, yettiği SINR, en az 0 dB, çünkü sınırlı güç çok PRB'de daha çok bit taşır. Pay = taşıyıcının PRB'leri / UL verisi olan UE sayısı; bölen en çok 8'dir (slottaki PUSCH yeri) ve 100 ms süzülür. Bütün taşıyıcı alınsaydı orta güçlü 4 UE'li hücrenin UL'si 8,2'den 5,8 Mb/s'e inerdi (benzetim, 20 MHz): PRB'leri paralel paylaşmak yerine sırayla, düşük SINR'la doldururlardı. Güç payı bütün PRB'lere yettikçe SINR üst uca çıkar, yetmiyorsa alt uca iner. PHR gelene kadar yalnız alt uca çıkarılır. Komut ±1 dB dışında verilir ve etkisi ölçülmeden yinelenmez. PHR, onu taşıyan TB'nin ilk iletimine göre okunur: UE onu orada hesaplamıştır ([321] 5.4.6). PUCCH için hedef P0'ın verdiği SINR'dır, ölçü `UciEntry.sinr_db`. TPC adımları [213] Tablo 7.1.1-1 ve 7.2.1'dedir. RAR TPC'si [213] Tablo 8.2-2: −6…8 dB.
- CSI raporu periyodu 40 slot (TRS ile aynı periyot; karar), ofset 2.13'te. Aynı slotta HARQ-ACK varsa ikisi tek F2 kaynağında birleşir (`simultaneousHARQ-ACK-CSI`, [213] 9.2.5.2). `csi1.detection.state` `Present` değilse rapor yok sayılır, son CQI korunur. UE'nin DCI kaçırdığı anlaşılamayan okumada CSI bitleri kaymış olabilir (2.3; ör. 7 yerine 14 okunur): şüpheli CQI yalnız eldekinden düşükse veya art arda iki kez aynı gelirse kullanılır (karar).

### 2.10 Zaman ilerletme

- Girdi: L1 `timing_offset_ns` (PUSCH, PUCCH F2). Üstel süzgeç, 100 ms (karar).
- T_A = 31 + yuvarla(offset / 260,4 ns), 0…63 ile sınırlı; N_TA,yeni = N_TA,eski + (T_A − 31)·16·64/2^μ ([213] 4.2). MAC CE: TAG kimliği 2 bit + T_A 6 bit ([321] 6.1.3.4).
- Komut, |offset| ≥ 1 adım olduğunda ve en geç `timeAlignmentTimer`/2'de bir gönderilir. ACK alınana kadar yeni komut üretilmez; komuttan sonra süzgeç sıfırlanır.
- **Rastgele erişimden sonraki komut** (karar): C-RNTI CE'li Msg3 yanıtlanınca, T_A = 31 olsa da, yinelenen TB'lerden önce bir komut gönderilir ve gNB zamanlayıcısını bu komutun ACK'inden sayar, çünkü RAR'daki TA'yı yok saymış ve zamanlayıcısı ardından dolmuş UE, komut gelene kadar HARQ-ACK dahil hiçbir şey gönderemez ([321] 5.2, 5.3.2.2).
- `timeAlignmentTimer` = ms10240 (karar). gNB aynı zamanlayıcıyı tutar. Dolunca UE, HARQ tamponlarını boşaltır ve PUCCH ile SRS'i bırakır ([321] 5.2): gNB DL/UL çizelgelemeyi keser, yalnız UL HARQ süreçlerini bırakır (`HarqRelease`; son NDI değerleri saklanır), ACK almamış DL TB'lerini tutar ve yinelenecek sayar (2.12), PDCCH emriyle RA başlatır ([212] 7.3.1.2.1). RA sonrası kaynaklar 2.6'daki yolla yeniden verilir.
- **PDCCH emri** (karar): çekişmelidir (`ra-PreambleIndex` = 0b000000, [321] 5.1.2), C-RNTI'ye DCI 1_0 ile yazılır, 40 ms'de bir yinelenir (DRX varsa etkin zamanda; 2.11'deki döngü de 40 ms'dir). Yanıtı en çok 40 slot = 20 ms sonra gelir (hesap: 2.12'deki Msg3 toplamı, emir beklemesi olmadan). İlk emirden sonraki 40 ms'de Msg3 gelmezse `RadioLinkFailure {TimingAlignment}` yazılır; emrin sonrası 2.12'dedir.
  - **Hücrede Msg3'ü beklenen bir RA varken hiçbir UE'ye emir yazılmaz**: `RachEntry`'den o RA'nın Msg3'ünün son sonucuna kadar bekletilir. Öndizi çekişmelidir; gNB onu hangi UE'nin gönderdiğini Msg3'ten önce bilemez. Emir, C-RNTI'ye gelen bir PDCCH olduğundan Msg3'ü yoldaki UE'ye çekişmeyi yanlışlıkla çözülmüş gösterirdi ([321] 5.1.5); kurtulmuş UE'ye ikinci RA ve ikinci bir RRCReconfiguration yaptırırdı.

### 2.11 DRX

**Karar:** Veri aşamasında DRX yapılandırılmaz; VoNR aşamasında (12, aşama 5) açılır. DRX yapılandırılmamış UE, PDCCH'yi sürekli izler ([321] 5.7); bu en düşük gecikmeyi ve en basit HARQ zamanlamasını verir. Uzun DRX UE'de desteklenen bir özelliktir ([306]); eklendiğinde yalnızca zamanlayıcıya "UE etkin mi" yüklemi girer (`UeSchedState::is_active(SlotPoint)`; şimdiden arayüzdedir ve DRX yokken `true` döner).

[NG114] 4.3.2, ağın DRX'i desteklemesini ister. VoNR aşamasındaki ses profili (karar):

| Parametre | Değer | Dayanak |
|---|---|---|
| `drx-LongCycleStartOffset` | ms40 | 2 ses paketi; bekleme ≤ 40 ms |
| `drx-onDurationTimer` | ms10 | 2 TDD periyodu: her iki yönde en az 2 fırsat |
| `drx-InactivityTimer` | ms10 | — |
| `drx-HARQ-RTT-TimerDL`, `…UL` | 56 sembol | En erken yeniden iletim 4 slot sonra (hesap: 2.3; slot 8/9 → 13/14) |
| `drx-RetransmissionTimerDL`, `…UL` | sl16 | Bir TDD periyodundan uzun |
| `shortDRX` | yok | — |

DL en kötü gecikme (hesap): 40 + 21 = 61 ms < 80 ms. Bekleyen SR, UE'yi etkin yapar ([321] 5.7); UL sesi döngüyü beklemez. Profil, yalnızca 5QI 1 ve 5 akışları etkinken uygulanır; veri başlayınca RRC ile kaldırılır.

- Uyuyan UE'ye DCI yazılmaz. İstisna: Msg3'ü yanıtlayan UL izni, UE'nin etkin olduğu kesin değilken de yazılır. RA'yı UE başlatmışsa DL DCI'sı çekişmeyi bitirmez ([321] 5.1.5) ve izni onDuration'a bekletmek `ra-ContentionResolutionTimer`'ı kaçırır; gNB, RA'yı kimin başlattığını Msg3'ten ayıramaz.

**Ses profili (karar):** çevrim 40 ms, on 10 ms, inactivity 10 ms, HARQ RTT 56/56 simge, yeniden iletim 16 slot. 5QI 1 DRB'si varken öteki DRB'ler 5 s sessizse açılır; onlarda veri görülünce en geç 1 s'de, video başlayınca ya da çağrı bitince kapanır. Başlangıç kayması CSI ve SRS'i kapsar. Active Time dışında CSI ve SRS gelmez, DTX sayılmaz.

### 2.12 Radyo bağlantı hatası (gNB tarafı)

UE kayıp sayılır ve CP'ye `RadioLinkFailure` gider:
- RLC AM `maxRetxThreshold`'a ulaştı ([322] 5.3.2), veya
- `rlf_dtx_count` (varsayılan 100) ardışık DTX, veya
- `timeAlignmentTimer` doldu ve PDCCH emrine yanıt gelmedi (2.10).

DTX sayımı: UE'nin iletim yapması gereken her fırsat bir olaydır: `CrcEntry` (`pusch.state`), HARQ-ACK veya CSI taşıyan `UciEntry` (`harq`, yoksa `csi1`; `detection.state = Dtx` veya `crc = Fail`). `Present` olan tek olay sayacı sıfırlar. Yalnız SR taşıyan `UciEntry` sayılmaz: orada `Dtx`, negatif SR'dir (`phy.md` 3.4). `NotProcessed` hiçbir sayaca girmez; SR için de negatif sayılmaz. Anahtar yenileme beklenirken `RadioLinkFailure` üretilmez (9.5). `skipUplinkTxDynamic` yapılandırılmaz; UE her izne iletim yapar.

**Kopma sürerken SLOT** (karar). İki nedende de veri çizelgelemesi durur; taşıyıcılar, yapılandırmalar ve `epoch` durur, RLC kabul kuralına uyan SDU'ları (9.5) almayı sürdürür, halkadaki komutlar uygulanır. Olay kopma başına bir kez yazılır ve SRB1'in o andaki `epoch`'unu taşır (6.6).

| | `Dtx`, `TimingAlignment` | `RlcMaxRetx`; `StopCell`'den sonra her UE (olaysız) |
|---|---|---|
| Durum | UE'nin taşıyıcıları sağlamdır; duyulması yeter | RLC varlığı bir SDU'yu teslim edemedi veya HARQ durumu silindi; yalnızca yeniden kurma düzeltir |
| HARQ süreçleri, NDI | `Dtx`: ikisi de durur; C-RNTI CE'li Msg3 yanıtlanırken yalnız UL süreç 0 bırakılır (2.6). `TimingAlignment`: UL süreçleri zamanlayıcı dolarken bırakılmıştır (2.10), son NDI değerleri saklanır, kurtulunca her UL süreci yeni TB ile ve NDI çevrilerek başlar; ACK almamış DL TB'leri durur, yoldaki sonuçları eskir, kurtulunca aynı NDI ve RV 0 ile yinelenir | `HarqRelease` ile bırakılır |
| SR | UL izniyle yanıtlanır | Yanıtsız |
| C-RNTI CE'li Msg3 | Olağan yol (2.6) | Yanıtsız: TC-RNTI bırakılır, çekişmeyi çözecek izin yazılmaz |
| PDCCH emri (2.10) | 40 ms'de bir, kopma bitene kadar | 40 ms'de bir, C-RNTI CE'li ilk Msg3 alınana kadar; sonra o C-RNTI'ye hiç PDCCH yazılmaz. Msg3'ten sonra 1,2 s içinde `QuiesceBearers {on_arrival = false}` veya `RemoveUe` gelmezse emirler yeniden başlar |
| Bitişi | C-RNTI CE taşıyan `tb_ok` Msg3'ün kendisi (TC-RNTI ile çizelgelenmiştir) veya SR'ye verilen izinle gelen, C-RNTI'li `tb_ok` PUSCH: `RadioLinkRecovered`; Msg3'te ardından `UlResourcesLost` (2.6). Ya da yeniden kurma veya `RemoveUe` | Yeniden kurma (`QuiesceBearers {on_arrival = false}`) veya `RemoveUe`. `on_arrival = true` olan bitirmez: yalnızca yenilemeyi hazırlar, RLC'yi sıfırlamaz |

- **`TimingAlignment`'ta UL ve DL neden ayrılır:** UE zamanlayıcı dolunca bütün HARQ tamponlarını boşaltır, NDI değerlerini saklar ([321] 5.2). "Sonraki iletim ilk iletimdir" kuralı yalnız MAC sıfırlamasındadır ([321] 5.12).
  - UL: boş tamponlu sürece gelen izin, NDI aynı olsa da, yeni iletimdir ([321] 5.4.2.1). gNB eski TB'yi sürdürseydi L1, UE'nin yeni TB'sini eski LLR'lerle birleştirir, CRC tutmazdı. Bu yüzden süreçler bırakılır.
  - DL: yeni TB'yi yine yalnız NDI ayırır ([321] 5.3.2.2). Süreç bırakılıp NDI çevrilseydi, DCI'sı kaçmış son TB'den sonraki TB sessizce kaybolurdu: A (NDI 1, ACK), B (NDI 0, DCI alınmadı), zamanlayıcı dolar, C (NDI 1) → UE C'yi A sayar. Yumuşak tampon boş olduğundan yineleme RV 0'dır.
- **Emir neden Msg3'te kesilir:** PDCCH emriyle başlamış RA'da, Msg3'ten sonra C-RNTI'ye gelen her PDCCH çekişmeyi çözülmüş sayar ([321] 5.1.5). 40 ms sonraki emir, 64 ms'lik `ra-ContentionResolutionTimer`'ın içine düşer; UE RA'yı başarılı sayar, yeniden kurma istemez ve 5 s'de düşerdi. 1,2 s, aşağıdaki 840 ms ile isteğin 84 ms'lik RA'sını ve hücre seçimine 276 ms'yi kapsar (hesap); yeniden başlayan emir, Msg3'ü yanıtsız kalıp RA'yı yine de bitmiş sayan UE'yi geri getirir.
- **Kurtulunca UL izni hemen verilir**, Msg3'te 2.6'daki çekişme izni budur; gönderilmiş ama alınamamış BSR'nin yinelenmesi için `retxBSR-Timer` (80 ms) beklenmez.
- **Kurtulma süresi, SR ile** (hesap): SR beklemesi 10 slot + SR → `Uci` 3 tik + izin L + 1 = 3 slot + izin → PUSCH 5 slot + sonuç 5 slot (`pusch_due`) = 26 slot = 13 ms; MAC süresiyle ≤ 14 ms.
- **Msg3 ile** (hesap): emir beklemesi 80 slot + L + 1 = 3 + UE hazırlığı 2 (N_T,2 + 0,5 ms = 0,93 ms, [213] 8.1) + PRACH beklemesi 20 + öndizi → Msg3 sonucu 15 (2.6) = 120 slot = 60 ms. Kaçan bir öndizi 20 ms, bir Msg3 yeniden iletimi 5 ms ekler: ≤ 85 ms. Başka UE'nin RA'sı emri o RA'nın süresi kadar geciktirir (2.10). Emir sayesinde UL verisi olmayan UE de kurtulur; gelen aramaya kapalı kalmaz.
- **`RlcMaxRetx`'te yeniden kurmaya geçiş** (hesap): yanıtsız RA denemesi en çok 10 + 10 + 64 = 84 ms'dir (PRACH periyodu + RAR penceresi + `ra-ContentionResolutionTimer`; BI ve Msg3 yeniden iletimi yokken). `preambleTransMax` = 10 deneme, 840 ms sonunda MAC, RRC'ye rastgele erişim sorunu bildirir ([321] 5.1.5); RRC bağlantı hatası sayar ve yeniden kurmayı başlatır ([331] 5.3.10.3). İsteğin gelmesi en çok 40 (emir) + 840 + `t311` 3000 + 84 = 3,96 s'dir; CP'nin 5 s'lik süresinin içindedir. Aynı hücrede seçim `t311`'den çok kısadır.

**CP**, bağlamı `t310 + t311` + 1 s boyunca tutar (hesap: 1 + 3 + 1 = 5 s; 6.6). `RadioLinkRecovered` veya yeniden kurma isteği gelmezse `UEContextReleaseRequest` (`radio-connection-with-ue-lost`) gönderir.

DRX'li UE'de DTX sayacı 100 · 40 ms = 4 s'de dolar (hesap).

### 2.13 UL kaynak düzeni

UL BWP tüm taşıyıcıdır; N = N_RB (51 / 106). Düzen 32 UE içindir, 36 UE'ye kadar çakışmasızdır (hesap: 36 UE × 40 slotun tümünde SR ve CSI kaynakları tarandı, çakışma 0).

**PRB haritası (karar):**

| 20 MHz PRB | 40 MHz PRB | Kullanım |
|---|---|---|
| 0 | 0 | PUCCH F0, A/B konumu (sembol 0–11); ortak küme (sembol 12–13) |
| 1 | 1 | PUCCH F0, C/D konumu |
| 2–3 | 2–3 | PUCCH F2, E/F konumu |
| 4–15 | 4–15 | PUSCH; **slot 19'da PRACH**: `msg1-FrequencyStart` = 4, 12 RB ([211] Tablo 6.3.3.2-1) |
| 16–46 | 16–101 | PUSCH |
| 47–48 | 102–103 | PUCCH F2, E/F konumu |
| 49 | 104 | PUCCH F0, C/D konumu |
| 50 | 105 | PUCCH F0, A/B konumu; ortak küme |

**PUSCH aralığı** (S = 0, L = 14):

| Çerçevedeki slot | PUCCH bandı dolu | PUCCH bandı boş |
|---|---|---|
| 8, 9, 18 | PRB 4–46 (43) / 4–101 (98) | 0–50 (51) / 0–105 (106) |
| 19 | PRB 16–46 (31) / 16–101 (86) | 16–50 (35) / 16–105 (90) |

- "Boş": o slotta başka hiçbir UE'nin SR, CSI, HARQ-ACK veya Msg4 onay kaynağı yoktur. Çizelgelenen UE'nin kendi UCI'si PUSCH'a bindirilir ([213] 9.3, [306] 4.2.7.10 `mux-SR-HARQ-ACK-CSI-PUCCH-OncePerSlot`, `mux-HARQ-ACK-PUSCH-DiffSymbol`).
- Slot 19'da PRB 4–15, PRACH sembolleri (9–12) dışında da PUSCH'a verilmez. Frekansta ayırma, PUSCH'u 9 sembole kısaltmaktan çok kaynak bırakır (hesap, PRB·sembol: 35·14 = 490 > 51·9 = 459; 90·14 = 1260 > 106·9 = 954).
- UL tepe hızı (hesap; 3 tam slot + slot 19, 64QAM / 256QAM): 20 MHz (3·40976 + 28168) / 10 ms = 15,1 / 20,0 Mb/s; 40 MHz (3·83976 + 71688) / 10 ms = 32,4 / 43,4 Mb/s.
- **PRACH isteği:** `PrachPdu`'yu MAC üretir. Açılışta PRACH tablosundan hesaplar, her çerçevede slot 19'un `UlTtiRequest.prach` alanına koyar: {format A2, `start_symbol` 9, `n_occasions_time` 1, `fd_occasion` 0}. RA kapalıyken (`SetAdmission`) koymaz.

**Ortak PUCCH kümesi:** `pucch-ResourceCommon` = 1: F0, sembol 12–13, PRB ofseti 0, döngüsel kaydırma {0, 4, 8} ([213] Tablo 9.2.1-1). r_PUCCH = ⌊2·n_CCE,0/N_CCE⌋ + 2·Δ_PRI. MAC, CCE ve PRI'yi r ∈ {0, 1, 2, 8, 9, 10} olacak şekilde seçer; böylece yalnızca PRB 0 ve N − 1 kullanılır ve slot başına 6 UE sığar ([213] 9.2.1). Bu küme özel yapılandırmadan önceki onaylar (Msg4) içindir. Başka PUCCH taşımayan PRB çifti önce seçilir (karar); böylece bir slottaki iki Msg4 onayı PRB paylaşmaz: 1 RX'te 15 dB güçlü iki komşu, DTX → ACK'i %1,4–2,4'e çıkarır, tek komşu ≤ %0,6'da tutar (benzetim).

**UE'ye özel kaynaklar:** u = UE'nin PUCCH dizini (0…35), g = u mod 6, q = ⌊u/6⌋. UE'nin tüm kaynakları 2 sembolde, aynı başlangıç sembolü 2g'dedir ve `intraSlotFrequencyHopping` açıktır.

| Kaynak kimliği | Konum | Biçim | 1. atlama PRB → 2. atlama PRB | Kullanım |
|---|---|---|---|---|
| 0 | A | F0 | 0 → N − 1 | SR; m0 = 4·⌊q/2⌋, 3 UE kaydırmayla ayrılır |
| 1 | B | F0 | N − 1 → 0 | Küme 0, PRI 0: HARQ-ACK ≤ 2 bit |
| 2 | C | F0 | 1 → N − 2 | Küme 0, PRI 1 |
| 3 | D | F0 | N − 2 → 1 | Küme 0, PRI 2 |
| 4 | E | F2, 2 PRB | 2 → N − 4 | CSI; küme 1, PRI 0: > 2 bit |
| 5 | F | F2, 2 PRB | N − 4 → 2 | Küme 1, PRI 1 |

- **SR:** periyot 10 slot, ofset 8 + (q mod 2).
- **CSI:** periyot 40 slot, ofset {8, 9, 18, 19, 28, 29, 38, 39}[q].
- **HARQ-ACK:** B–F kaynakları grup içinde paylaşılır; MAC, slot başına doluluğu ızgarada tutar ve boş kaynağın PRI'sini DCI'ya yazar. B, C, D'de kaynak başına bir UE vardır: 2 bit HARQ-ACK + SR 8 kaydırma kullanır (`phy.md` 3.4). Slot başına kapasite: 1 bit için 18 UE; 2 ve daha çok bit için 6 UE, çünkü ikinci onay aynı grubun üç F0 kaynağından bir ikincisini ister (aşağıda, "Kaçan DCI"). Boş kaynak yoksa PDSCH çizelgelenmez.
- Küme, toplam UCI boyuyla seçilir ([213] 9.2.5.2): CSI veya > 2 bit varsa küme 1. F2: `nrofPRBs` 2, `maxCodeRate` 0,25: 2·2·8·2 = 64 bit · 0,25 = 16 bit ≥ 4 HARQ + 1 SR + 4 CQI (hesap).
- **Kaçan DCI ACK okunmaz** (karar). UE son DCI'ları almamışsa onayı aldığı son DCI'nın kaynağından ve o kadar bitle gönderir ([213] 9.1.3.1, 9.2.3). MAC, DCI'ya yalnız eksik yanıtın tam yanıttan ayırt edildiği kaynağı yazar; böyle kaynak yoksa PDSCH çizelgelenmez. UE'nin slottaki önceki her DCI'sı ve yalnız CSI gönderdiği durum ayrı ayrı denetlenir:

| Slotta | Aynı kaynak yeniden kullanılır mı |
|---|---|
| F0 (≤ 2 bit) | Hayır: tek ACK ile iki ACK aynı kaydırmadır, NACK + SR de NACK, ACK ile aynıdır ([213] Tablo 9.2.3-3, 9.2.3-4, 9.2.5-1) |
| F2, SR ve CSI yok | Evet: kod doğrusaldır ([212] 5.3.3.3), eksik bitler NACK okunur |
| F2, SR var, CSI yok | Hayır: UE'nin SR biti eksik ACK'in yerine kayar |
| F2, CSI var | n_rb aynıysa evet: d bit eksikse CSI alanının son d biti 0 okunur. Bu bitler 0 ise MAC o ACK'e güvenmez, `Dtx` sayar ve TB'yi yineler |

  CSI slotunda dört DCI'nın ilk üçü F'yi (6–8 bit, 1 PRB), dördüncüsü E'yi (9 bit, 2 PRB) kullanır. CQI 15'te hiçbir ACK şüpheli değildir; tepe hız düşmez. CSI slotunda tek onaya izin veren daha yalın kural, tek UE'nin DL slotlarının 3/32'sini boş bırakırdı (hesap). Bütün kaçırma alt kümeleri `tests/ran/grid`'de taranır.
- **Msg4 yinelemesinin onayı** (karar). RRCSetup'ı uygulamış UE, onayı ortak kaynaktan değil kendi küme 0'ından gönderir ([213] 9.2.1); gNB hangisinin geçerli olduğunu bilemez. Böyle bir yinelemede onay, UE'nin SR veya CSI anı olan UL slotuna düşürülmez: SR o PUCCH'e katılır ve hiç duyulmazdı. PRI, hem ortak hem UE'ye özel kaynağı boş olanlardan seçilir; ikisi de tutulur, yalnız ortak olan dinlenir.
- **Yenilemede CSI belirsizliği** (karar). `ReconfigureUe` ile `ActivateConfig` arasında gNB, UE'nin hangi CSI raporunu taşıdığını bilemez; kaynak yenilemede (2.6) UE'de hiç rapor yoktur. Kümeyi CSI belirlediğinden gNB onayı küme 1'de beklerken UE küme 0'da gönderirdi: onay bulunmaz, başka UE'yle çakışabilir. PUSCH'ta da CSI'nin RE'leri uymaz. Bu yüzden, etkin veya hazırlanan yapılandırmada CSI anı olan UL slotuna o UE için ne onay ne PUSCH verilir. Kaynaklar arada yeniden bırakılsa da belirsizlik sürer: hazırlanan yapılandırmayı taşıyan mesaj hâlâ yolda olabilir. Bu slotlar periyotta (40 slot) bir veya iki tanedir. CSI, `AddUe`, `UlResourcesLost` ve `TimingAlignmentLost`'tan sonra da `ActivateConfig`'e kadar belirsizdir. Yenilemenin Msg3'ü SR, CSI ve SRS'i geri getirir.
- **F2'nin gerçek PRB sayısı** (`PucchPdu.n_rb`): HARQ-ACK taşıyan F2'de UE, `nrofPRBs`'yi değil kod hızını sağlayan en az PRB'yi kullanır ([213] 9.2.3, 9.2.5.1, 9.2.5.2). MAC aynı hesabı yapar:

| UCI | n_rb | Bu yapılandırmada (M = 2, N_sym = 2, r = 0,25) |
|---|---|---|
| HARQ-ACK var | min(M, ⌈O / (8·N_sym·2·r)⌉), O = O_ACK + O_SR + O_CSI + O_CRC | O = 3–8 bit: 1 PRB; O ≥ 9 bit: 2 PRB |
| HARQ-ACK yok (CSI, CSI + SR) | M | 2 PRB |

  O_CRC, 11 bite kadar 0'dır ([212] 6.3.1.2); düzenimizde O en çok 9 bittir. İlk PRB değişmez, sayı iki atlamada da aynıdır. Izgarada kaynağın M PRB'si ayrılı kalır.
- Aynı başlangıç sembolünün nedeni: SR, HARQ-ACK ve CSI'nin aynı sembolde başladığı durumda birleştirme UE'de zorunludur, farklı sembolde isteğe bağlıdır ([306] 4.2.7.10). Slotta iki PUCCH de isteğe bağlıdır (`twoPUCCH-F0-2-ConsecSymbols`); bu yüzden UE slot başına tek PUCCH gönderir. F0/F2 atlaması zorunludur (`pucch-F2-WithFH`, `pucch-F0-2WithoutFH`).

**SRS:** özel slotun son sembolü (13), 1 port, tarak 2, `c-SRS` 13 (48 PRB) / 25 (104 PRB), `b-SRS` 0 ([211] Tablo 6.4.1.4.3-1), periyot 40 slot, ofset {7, 17, 27, 37}. Kapasite 4 · 2 tarak · 8 kaydırma = 64 UE (hesap). Güç alanları (`SRS-ResourceSet`, [331] 6.3.2) PUSCH ile aynıdır (karar): `p0` = `p0-NominalWithGrant`, `alpha` = 1.

---

## 3. RLC

### 3.1 Kipler

| Kip | Kullanım | SN | Başlık |
|---|---|---|---|
| UM | 5QI 1 ve 5QI 2 DRB'leri (6.8) | 5QI 1: 6 bit; 5QI 2: 12 bit | tam SDU 1 B; bölüt 1 B (6 bit) / 2 B (12 bit), +2 SO |
| AM | SRB1, SRB2: 12 bit; DRB: 18 bit | 12 / 18 bit | 2 B / 3 B (+2 SO) |

BCCH, PCCH ve CCCH standartta RLC TM kullanır ([331] 9.1.1). TM başlık eklemez ve bölütlemez ([322] 5.2.1); MAC bu mesajların baytlarını olduğu gibi taşır, TM varlığı yazılmaz (karar).

Kaynak: [322] 6.2.2, [331] 9.1.1, 9.2.1. 18 bit SN gerekçesi: AM penceresi 12 bitte 2048, 18 bitte 131072 ([322] 7.2). 153,9 Mb/s ve 1400 bayt pakette 13,7 bin paket/s (hesap); 2048 pencere yalnızca 149 ms'lik veridir, yeniden iletim ve raporlama birikince durur.

### 3.2 AM gönderici

- Öncelik: kontrol PDU > yeniden iletim > yeni veri ([322] 5.2.3.1.1).
- Bir PDU, tek SDU veya tek SDU bölütü taşır; birleştirme yoktur. SI: 00 tam, 01 ilk, 10 son, 11 orta. SO yalnızca ilk olmayan bölütte ([322] 6.2.2.4).
- MAC boyutu verir; RLC `pull_pdu(span)` ile başlığı yazar, yükü kopyalar. Kalan yer başlık + 1 bayttan küçükse bölütleme yapılmaz.
- Yoklama (P biti): `pollPDU`, `pollByte`, tamponların boşalması veya pencere durması ([322] 5.3.3.2). `t-PollRetransmit` dolunca ([322] 5.3.3.4):
  - gönderilecek yeni SDU ve yeniden iletim yoksa (onay bekleyenler hariç) veya pencere durmuşsa, gönderilmiş en büyük SN'li onaysız SDU yeniden iletim kuyruğuna alınır (karar; standart, onaysız herhangi bir SDU'ya izin verir);
  - her durumda sonraki AMD PDU'ya P biti konur. Kuyrukta zaten veri varsa yalnızca P biti yeterlidir; fazladan SDU yinelenmez.
  - P bitini taşıyacak PDU kalmazsa (süre dolduğunda yeniden iletim bekliyordu, sonra gelen STATUS onu onayladı) ve onaysız SDU varsa, sonraki `tick()` en büyük SN'li onaysız SDU'yu yeniden iletim kuyruğuna alır (karar). Standart yalnız sonraki AMD PDU'ya P konmasını ister ([322] 5.3.3.4); PDU olmayınca yoklama hiç gitmez ve taşıyıcı yeni SDU gelene kadar durur.
  - POLL_SN'yi kapsayan STATUS PDU zamanlayıcıyı durdurur ([322] 5.3.3.3).
- STATUS PDU alma: ACK_SN altındaki SDU'lar serbest bırakılır; NACK (SOstart/SOend ve NACK aralığı dahil) yeniden iletim kuyruğuna girer ([322] 6.2.2.5).
- RETX_COUNT, `maxRetxThreshold` olunca CP'ye bildirim.
- Atma: yalnızca hiçbir bölütü alt katmana verilmemiş SDU atılır; AM'de SN boşluğu açılmaz ([322] 5.4).

### 3.3 AM alıcı

- Durum değişkenleri: `RX_Next`, `RX_Next_Highest`, `RX_Highest_Status`, `RX_Next_Status_Trigger` ([322] 7.1).
- Bölütleri SO sıralı liste ile birleştirir; tüm baytlar gelince SDU sırasız olarak PDCP'ye verilir. Sıralama PDCP'dedir.
- STATUS tetikleri: yoklama, `t-Reassembly` dolması; `t-StatusProhibit` ile sınırlı ([322] 5.3.4).
- Yoklama geciktirmesi: P bitli PDU'nun SN'i x için, x < RX_Highest_Status veya x ≥ RX_Next + AM_Window_Size ise STATUS hemen tetiklenir; değilse bu koşul sağlanana kadar bekletilir. PDU atıldıysa hemen tetiklenir ([322] 5.3.4). Böylece sırası bozuk gelen PDU'lar için erken NACK üretilmez.
- **Yer yok** (halka dolu, yarım SDU sınırı dolu veya birleştirme bloğu yok): PDU alınmamış sayılır, durum değişkenleri ilerlemez, STATUS onu onaylamaz. P biti varsa STATUS yine hemen tetiklenir (karar; standart bunu pencere dışı ve yinelenen PDU için yazar, [322] 5.2.3.2.2, 5.3.4). Yanıt verilmezse eş, `t-PollRetransmit` dolunca yalnız en büyük SN'li SDU'yu yineleyebilir ([322] 5.3.3.4), eksik olanı öğrenmez ve bağlantı kalıcı durur. Halka dolu kaldıkça eşin RETX_COUNT'u artar: SRB'de yaklaşık 47 ms, DRB'de 361 ms sonra `maxRetxThreshold`'a varır (benzetim, tek yön gecikme ≤ 8 slot).
- STATUS PDU, verilen yere sığacak kadar ve en çok 2048 B kurulur (karar). Sığmazsa ACK_SN, raporda eksik gösterilmeyen ilk eksik SDU'nun SN'idir ([322] 5.3.4). Bir slotta taşıyıcı başına en çok 8 STATUS okunur (karar); fazlası atılır, raporu kendi `t-PollRetransmit`'imiz yeniden ister.
- **STATUS kurma bütçesi (karar):** bir slotta bütün hücrenin STATUS'ları için 6144 birim iş yapılır; birim, yazılan bir bayt veya taranan 64 SDU'luk pencere sözcüğüdür. Bütçe dolmadan başlayan rapor bitirilir; en uzunu 2048 bayt ve en çok yaklaşık 3400 sözcüktür (hesap: 2048 pencere sözcüğü + 681 NACK başına 2). Bütçe olmasaydı bir UE, 16 DRB'sinde birer SDU atlayarak aynı slotta 16 uzun rapor doğururdu. Sırası gelmeyen taşıyıcının STATUS'u `pending_bytes()`'ta görünmez, verisi sürer; sonraki slotta, sırasını almış olanlardan önce gelir. Böylece MAC'in sorma sırası ne olursa olsun her taşıyıcının raporu sonlu sayıda slotta çıkar. Rapor bir kez kurulur ve eksikler değişene kadar saklanır: `pending_bytes()` ile `pull_pdu()` aynı raporu kullanır. 18 taşıyıcısı da en uzun raporu borçlu olan UE'nin RLC'deki slot payı ortalama 24–40 µs, en çok 57 µs'dir (ölçüm: i7-1355U, `taskset -c 2`, OTHER öncelik, soğuk önbellek, `ran_rlc_bench --benchmark_filter=ReportsOfAUe`, 200 slot).

### 3.4 UM

- Gönderici: SN yalnızca bölütlenen SDU'da vardır; tam SDU'nun başlığında SN yoktur ([322] 6.2.2.3). TX_Next, SDU'nun son bölütü gönderilince artar. `pending_bytes()`, her SDU'nun bir PDU'da çıkacağını sayar: tam SDU'da 1 B, başlanmış SDU'nun kalanında 3 B (6 bit) / 4 B (12 bit) başlık.
- Alıcı: tam SDU hemen PDCP'ye verilir. Bölütler SN'e göre birleştirilir; pencere 32 (6 bit) / 2048 (12 bit) ([322] 7.2). `t-Reassembly` dolunca eksik SDU atılır. Penceredeki teslim edilmiş bir SDU'nun yinelenen bölütü atılır (karar; standart yalnız RX_Next_Reassembly'den öncekini atar, [322] 5.2.2.2.2). Tam SDU'da SN olmadığından yinelenen tam SDU iki kez verilir; onu PDCP atar.
- **Yer yok** (64 yarım SDU, birleştirme bloğu; 3.5): eş yeniden göndermediğinden yeni bölüt yeğlenir. Ondan önceki yarım SDU'lardan en eskisi (blok yoksa, aynı boyda blok tutan en eskisi) ve ondan öncekiler, `t-Reassembly` onlar için dolmuş gibi bırakılır: RX_Next_Reassembly ilerler, zamanlayıcı koşulları yeniden bakılır (karar). Böyle bir SDU yoksa veya SDU'nun 16 aralığı doluysa bölüt kaybolmuş sayılır; durum değişkenleri değişmez.
- Yeniden iletim ve STATUS yoktur. `rlc_status`'taki `Delivered`, UM'de "gönderildi veya atıldı" demektir; PDCP tamponu o zaman bırakır. Slot başına en çok bir kez, sonraki `tick()`'te bildirilir; atılanlar hemen. Başlanmış bir SDU'nun arkasında atılanlar onunla birlikte bildirilir, çünkü bildirim ardışık son SN'dir. Alıcıda halka doluysa SDU atılır.
- Kuyruktaki SDU, PDCP `discardTimer` süresini aşarsa ve hiçbir bölütü gönderilmemişse atılır ([322] 5.4). RLC µs saatini bilmediğinden denetimi MAC her slotta `discard_expired(now_us)` ile yaptırır; dönen sayı PER ölçümüne girer (2.4.1). Yaş, 32 bit saatin işaretli farkıdır: `ran-up`'ın yazdığı varış, slotun saatinden sonra olabilir.

### 3.5 Tampon yapısı

| Yapı | İçerik |
|---|---|
| `tx_queue` | SPSC halkadan gelen `RlcSdu` (tampon başvurusu, PDCP SN, varış zamanı) |
| `tx_window` | SN mod kapasite ile dizinli dairesel dizi; kapasite 2'nin kuvveti, varsayılan 8192 (hesap: 13,7 bin paket/s · 0,3 s = 4122; üst kuvvet 8192) |
| `retx_list` | (SN, SO başı, SO sonu) sabit havuzlu liste |
| `rx_window` | AM_Window_Size'ın tamamı ([322] 7.2), SN başına 1 bit. Yarım SDU'lar SN sıralı ayrı listede: varlık başına en çok 64, SDU başına en çok 16 aralık (karar). Yer yoksa yeni SDU'dan ilerideki yarım SDU'ların sonuncusu, blok yoksa bunlardan aynı boyda blok tutanların sonuncusu bırakılır; öyle bir SDU yoksa yeni PDU alınmamış sayılır (3.3). Bırakılan SDU onaylanmamıştır, eş onu yeniden gönderir. |
| `rx_window`, UM | 2048 SDU, SN başına 1 bit. Yarım SDU'lar aynı sınırlarla (64; 16 aralık), aynı paydan |

**Birleştirme bloklarının payı (karar):** Birleştirilmekte olan SDU'lar `pkt_slot`'un en çok 4096, `pkt_slot_large`'ın en çok 128 bloğunu tutar. Bunların yarısı UE'lere eşit ayrılır: UE başına 4096 / 2 / 32 = 64 ve 128 / 2 / 32 = 2 blok (hesap). Öteki yarısı ilk isteyenindir; bir UE en çok yarısını, 2048 ve 64 bloğu tutar. `pkt_slot_large`'dan yalnız, gelen bölütlerinin ucu 2304 baytı aşan SDU blok alır; küçük blokların payı bitse de kısa SDU büyük blok almaz. Alsaydı, tamamlanan SDU payda sayılmadığından üç UE birkaç baytlık SDU'larla bütün büyük blokları tüketebilirdi (hesap: 2 · (18 · 64 − 64) = 2176 ≥ 2048 ortak blok; bir slotta 696 / 2 = 348 kısa SDU, 2.7). Pay veya havuz bitince AM varlığı, yeni SDU'dan ileride olup aynı boyda blok tutan yarım SDU'larından sonuncusunu bırakır; yoksa bölüt alınmamış sayılır, eş onu STATUS'la yeniden gönderir. UM'nin kuralı 3.4'tedir. Pay, birleştirilmekte olan SDU'ları sayar: başka UE'lerin yarım SDU'ları ne tutarsa tutsun her UE kendi payını bulur. Tamamlanıp `ul_sdu`'da veya PDCP sıralamasında bekleyen SDU'nun bloğu payda sayılmaz; onu PDCP'nin 128 blokluk sınırı (9.3) ve `t-Reordering` sınırlar.

**Tamamlanan SDU'ların blokları (karar):** İki havuz da paydan büyüktür; fark, tamamlanıp henüz bırakılmamış SDU'larındır. Fark olmasaydı bir UE, `t-Reordering` boyunca PDCP'de beklettiği 128 büyük SDU ile öteki UE'lerin büyük SDU'larını durdururdu. Hesap: `ran-up` halkada bekleyeni 2 ms'de, `ran-cp` 10 ms'de işler (11); 2 ms'ye en çok 2, 10 ms'ye en çok 4 UL slotu düşer (2.2).

| Tutan | `pkt_slot` | `pkt_slot_large` |
|---|---|---|
| Birleştirme payı | 4096 | 128 |
| PDCP sıralaması (9.3) | 128 | 128 |
| Yolda: `ul_sdu`, `ul_srb` | 2 slot · 696 alt PDU (2.7) + `ul_srb` 512 = 1904 | payın tamamı bir slotta tamamlanabilir: 128; yeni gelenler 4 · 14081 / 2305 = 24 |
| N3 kuyruğu (9.3) | 512 + 32 = 544 | 32 + 32 = 64 |
| Toplam | 6672 | 472 |

Hiç ilerlemeyen yarım SDU için süre sınırı yoktur (karar). AM alıcısı bölüt atmaz: `t-Reassembly` dolunca yalnızca STATUS tetiklenir ([322] 5.2.3.2.4, 5.3.4), atma yordamı yalnızca göndericidedir ([322] 5.4). Süreyle bırakmak, yavaş ama sağlam bağlantıda alınmış baytları yeniden istetir ve eşin RETX_COUNT'unu yükseltirdi. Gerekmez de: takılan SDU yalnızca kendi UE'sinin payından yer; taşıyıcı yeniden kurulunca, silinince veya UE bırakılınca (2.12) blok döner.

Pencere kapasitesi AM penceresinden küçüktür; dolunca pencere durması gibi davranır ve yoklama tetiklenir. Yazılım penceresi bellek ve önbellek içindir, protokol davranışını değiştirmez.

### 3.6 Parametreler

UM ve 5QI 5 değerleri 6.8.2'dedir.

| Parametre | SRB1/SRB2 | DRB AM | Dayanak |
|---|---|---|---|
| `sn-FieldLength` | size12 | size18 | [331] 9.2.1; karar |
| `t-PollRetransmit` | ms45 | ms45 | [331] 9.2.1 |
| `pollPDU` / `pollByte` | infinity / infinity | p64 / kB500 | karar |
| `maxRetxThreshold` | t8 | t32 | [331] 9.2.1; karar |
| `t-Reassembly` | ms35 | ms35 | 3 yeniden iletim: 3 · 7 = 21 ms (hesap, 2.3) |
| `t-StatusProhibit` | ms0 | ms10 | [331] 9.2.1; karar |

---

## 4. PDCP

### 4.1 Biçim

| Taşıyıcı | SN | Başlık | MAC-I |
|---|---|---|---|
| SRB | 12 bit | 2 B: R×4 + SN | 4 B, her zaman |
| DRB | 18 bit | 3 B: D/C + R×5 + SN | 4 B, UP bütünlüğü açıksa |

Kaynak: [323] 6.2.2, 7.2. En büyük SDU 9000 bayt ([323] 4.3.1). 18 bit SN gerekçesi: Window_Size = 2^(SN−1) ([323] 7.2); 12 bitte 2048 paket yüksek hızda yetmez.

EHC, UDC, çoğaltma ve DAPS yoktur (karar). ROHC yalnızca 5QI 1 DRB'sindedir (4.6); diğer DRB'lerde `headerCompression = notUsed`.

### 4.2 Gönderici

1. SDAP'tan gelen SDU, SN'siz kuyruğa girer; `discardTimer` (ms150, karar) varış zamanıyla başlar.
2. RLC'nin istediği doluluk kadar SDU çekilir. Hedef doluluk: 153,9 Mb/s · 2 ms / 8 = 38 kB, güvenlik katsayısı 2 ile 77 kB (hesap; 2 ms UP thread'inin hedef azami gecikmesi).
3. COUNT = TX_NEXT; SN atanır; TX_NEXT artar ([323] 5.2.1). İşlem sırası:
   a. ROHC varsa başlık sıkıştırılır (4.6).
   b. Bütünlük varsa MAC-I, PDCP başlığı + SDAP başlığı + veri üzerinde hesaplanır ve sona eklenir ([323] 5.9).
   c. Veri **ve MAC-I** birlikte şifrelenir. PDCP başlığı, SDAP başlığı ve SDAP kontrol PDU'su şifrelenmez ([323] 5.8).
4. RLC'ye verilir. Teslim bildirimi gelene kadar SDU tamponu tutulur.

SN, RLC'ye verilirken atanır. Bu nedenle süresi dolan SDU'lar SN almadan atılır; UE'de `t-Reordering` beklemesine yol açan boşluk oluşmaz.

Havadaki SDU sayısı Window_Size'ın altında tutulur (HFN kayması olmaz, [323] 5.2.1).

**DRB başına pay (karar):** DRB'nin tuttuğu SDU sayısı (SN'siz kuyruk + RLC'nin henüz bırakmadıkları) boş yer sayısından büyükse yeni SDU atılır ve sayılır. Birlikte dolan n DRB'nin her biri yerlerin 1/(n+1)'ini tutar. Boşalmadan art arda dolarlarsa k'ıncı DRB 1/2^k'sını tutar; bu yüzden her açık DRB'ye payından bağımsız 16 SDU'luk yer ayrılır. `pkt_up` ve `pkt_up_large` ayrı sayılır; yer sayıları 9.1'dedir.
- Ortak bölüm 14 336 − 16 · (açık DRB sayısı) yerdir. Yukarıdaki kural yalnız ona uygulanır: DRB'nin 16'dan fazlası, ortak bölümün bekletilen 2048 yer dışındaki boş yerleriyle karşılaştırılır. En çok DRB'de (32 · 16 = 512) ayrılan yer 8192, ortak bölüm 6144'tür (hesap); `static_assert` ile denetlenir. Kapanan DRB'nin yeri, son SDU'su bırakılınca ortak bölüme döner.
- Ortak bölümün son 2048 yeri kimseye verilmez, sonradan açılan DRB'ler içindir: UE başına 4 DRB'den (6.8.1) 32 · 4 · 16 (hesap). Açılacak DRB daha azsa o kadarı bekletilir. Hiç SDU bırakılmadan 128'den çok DRB açılırsa DRB yine açılır; eksik yeri, ortak bölüme dönen ilk yerlerle tamamlanır. Boş duran DRB'nin yeri başkasına verilmez.
- `pkt_up_large`'ın 384 yeri 512 DRB'nin her birine 1 blok ayırmaya yetmez. Bu yüzden en çok 128 açık DRB'ye (UE başına 4) birer blok ayrılır; kalan 256 ortaktır (hesap: 384 − 128). Sonrakilerin güvencesi ve önceliği yoktur. Bir DRB kapanınca yeri, isteyen ilk yeri eksik DRB'ye geçer.
- Durum raporuyla sırasından önce onaylanan SDU'nun bloğu bırakılır, yeri öncekiler onaylanana kadar sayılır. Sayılmasaydı ilk SDU'yu hiç onaylamayan UE, her yeniden kurmada payı kadar yer daha tutardı.
- Kural `discardTimer`'dan bağımsızdır; 5QI 5'in sonsuz `discardTimer`'ında da kuyruk sınırlıdır.
- Onay bekleyenler de sayılır. RLC AM penceresi (8192 SDU, 3.5) ve en çok 2 · 77 kB doluluk, 100 baytlık pakette DRB başına 8192 + 154 000 / 107 = 9631 SDU eder (hesap); yalnızca kuyruk sınırlansaydı onay göndermeyen iki UE havuzu bitirirdi.
- Tek açık ve dolu DRB'nin payı 16 + (14 336 − 16 − 2048) / 2 + 1 = 6153 SDU'dur: 100 baytlık paketle 153,9 Mb/s'de 32 ms'lik, 1400 baytta 448 ms'lik veri (hesap).

### 4.3 Alıcı

[323] 5.2.2 adımları:
- RCVD_HFN: SN < SN(RX_DELIV) − Window_Size → HFN + 1; SN ≥ SN(RX_DELIV) + Window_Size → HFN − 1; aksi halde HFN.
- Önce veri + MAC-I'nin şifresi çözülür (SDAP başlığı hariç), sonra MAC-I doğrulanır ([323] 5.8, 5.9). Hata: PDU atılır, sayaç artar, CP'ye bildirilir. PDCP Control PDU şifresiz ve MAC-I'sizdir.
- RCVD_COUNT < RX_DELIV veya tekrar → atılır.
- COUNT = RX_DELIV'den ardışık olanlar SDAP'a verilir. `t-Reordering` ile RX_REORD ([323] 5.2.2.2). Bir çağrıda SDAP'a en çok 256 SDU verilir; RX_DELIV hemen ilerler, kalanlar sonraki çağrılarda aynı sırayla verilir.
- Sıralama penceresi, bütün DRB'lerin paylaştığı 256 yuvalık sayfalardır; DRB başına 2^17'lik dizi 1,07 GB tutardı (hesap: 512 · 131072 · 16 B). DRB başına 2 sayfa ayrılmıştır, 256 sayfa ortaktır (1280 sayfa, 5,3 MB). Sayfa ya da kopya için blok kalmazsa eksik SDU beklenmez, RX_DELIV `t-Reordering` dolmuş gibi ilerler. Gelmiş SDU'lar kaybolmaz (istisna: bütün pencereyi atlayan UE'nin yeni SDU'su ve `close()`'da 256'dan fazlası; ikisi de sayılır); eksik SDU sonra gelirse atılır.

SRB'de `t-Reordering` = sonsuz ([331] 9.2.1). Sırası gelmeyen SRB mesajına yer yoksa (9.3) mesaj atılır, sayılır, SRB'nin bekleyenleri hemen bırakılır ve epoch başına bir kez `on_srb_stuck` bildirilir: RLC onayladığı için UE mesajı yinelemez, bağlantı bırakılır. DRB AM: ms80 (karar; `t-Reassembly` 35 + STATUS 10 + yeniden iletim 7 + RLC AM ikinci tur payı).

### 4.4 Güvenlik algoritmaları

gNB'de NEA0, 128-NEA1, 128-NEA2 ve NIA0, 128-NIA1, 128-NIA2 zorunlu; NEA3/NIA3 isteğe bağlıdır ([501] 5.3.2, 5.3.3).

| Aşama | Algoritma |
|---|---|
| 1 | NEA0, NEA2, NIA2 |
| 2 | NEA1, NIA1 |
| 3 | NEA3, NIA3 |

Seçim: gNB'nin yapılandırılmış öncelik listesi ile NGAP `UESecurityCapabilities` kesişimi ([501] 6.7.3.0). Varsayılan: NIA2 > NIA1, NEA2 > NEA1 > NEA0. NIA0 yalnızca test yapılandırmasında açılır; UP bütünlüğünde kullanılamaz ([501] 5.3.3).

| Algoritma | Girdi | Kaynak |
|---|---|---|
| NEA2 | AES-128-CTR; ilk sayaç bloğu COUNT ‖ BEARER ‖ DIRECTION ‖ 0^26 (üst 64 bit) + 64 bit sayaç, 0'dan | [401] B.1.3 |
| NIA2 | AES-128-CMAC(COUNT ‖ BEARER ‖ DIRECTION ‖ 0^26 ‖ MESSAGE), ilk 32 bit | [401] B.2.3 |
| NEA1, NIA1 | SNOW 3G | [501] D.2.1.2, D.3.1.2 |
| NEA3, NIA3 | ZUC | [501] D.2.1.4, D.3.1.4 |

BEARER = RB kimliği − 1 ([323] 5.8, 5.9); DIRECTION: 0 UL, 1 DL ([501] D.2.1.1).
SRB1'de SecurityModeCommand'dan ilk korumalı mesaja kadar, MAC-I'si 0 dolgusu olan ([323] 6.3.4) en çok 4 mesaj RRC'ye sorulur (karar); RRC yalnız ULInformationTransfer ile SecurityModeFailure'ı kabul eder ([331] B.1), başkası bütünlük hatasıdır.
**Karar (tek gerçekleme): NEA2 ve NIA2 için kendi AES çekirdeğimiz.** `/src/common/crypto` içinde tarafımızca yazılır; gNB'nin PDCP'si ve çekirdek ağın NAS'ı aynı kodu kullanır (`core-network.md` 3.4). İki arka ucu vardır: x86 (AES-NI, VAES) ve Arm Crypto Extensions (Orin NX; `orin-nx.md`).

OpenSSL, AES-CTR/CMAC dışındaki ilkeller içindir: MILENAGE, TUAK, HMAC-SHA-256 (KDF), X25519, P-256 (`core-network.md` 3.6). İstisna: SUCI Profil A/B'nin AES-128-CTR'ı ve anahtar saklamadaki AES-256-GCM de OpenSSL iledir. NEA2/NIA2 için OpenSSL yalnızca birim testinde referanstır.

| İşlem | Boy | P: kendi | P: OpenSSL | E: kendi | E: OpenSSL |
|---|---|---|---|---|---|
| NEA2 | 64 B | 9 ns | 109 ns | 21 ns | 176 ns |
| NEA2 | 300 B | 28 ns | 182 ns | 78 ns | 255 ns |
| NEA2 | 1400 B | 100 ns | 344 ns | 304 ns | 430 ns |
| NIA2 | 64 B | 30 ns | 219 ns | 61 ns | 335 ns |
| NIA2 | 300 B | 188 ns | 471 ns | 306 ns | 707 ns |
| NIA2 | 1400 B | 1153 ns | 1536 ns | 1430 ns | 2307 ns |

(ölçüm, Bölüm 14; x86, OpenSSL 3.0.2. Saat ölçüm sırasında P 2,4–2,6, E 1,9–2,0 GHz idi; süreler saatle ters orantılıdır. Kendi NEA2: VAES yolu. OpenSSL NEA2: EVP, bağlam yeniden kullanılır. OpenSSL NIA2: en hızlı kullanım biçimi; anahtar bir kez kurulur, pakette `CMAC_Init(ctx, NULL, 0, NULL, NULL)`.) `ran-up` E çekirdeğindedir (`platform.md` 2.4): 40 MHz tepe hızında NEA2 + NIA2, çekirdeğin %2,4'ü (hesap: 13,7 bin · 1,734 µs), NIA2 4'lü gruplarla %1,1'i (13,7 bin · 0,797 µs); OpenSSL ile %3,7 (13,7 bin · 2,737 µs). NEA1 + NIA1, 1400 B'de E çekirdeğinde 2,56 + 0,72 µs'dir: %4,5. Seçim gerekçesi:
- NIA2, her boyda 1,3–7,2 kat hızlıdır; SRB ve NAS'ta bütünlük her zaman açıktır.
- NEA2, her boyda 1,4–12 kat hızlıdır; fark kısa paketlerde (ses, TCP onayı) en büyüktür.
- `CMAC_*` işlevleri OpenSSL 3.0'da kullanımdan kaldırılmış sayılır (`openssl/cmac.h`, `OSSL_DEPRECATEDIN_3_0`); yerini alan `EVP_MAC`, pakette yeniden anahtarlama veya bağlam kopyası ister ve P çekirdeğinde en az 222–1018 ns sürer (ölçüm).
- 4.5'teki yeniden şifreleme ve NIA2'nin 4'lü toplu yolu OpenSSL arayüzünde yoktur.
- OpenSSL 3.0.2'de SNOW 3G ve ZUC yoktur (`core-network.md` 3.6).
- [IPSEC-MB] NEA/NIA 1–3'ü kapsar, ancak NASM ≥ 2.14 gerektirir; bu makinede kurulu değildir. Yük küçük olduğundan ek derleyici bağımlılığı kazanç getirmez.

Uygulama:
- NEA2, x86: 8 sayaç bloğu; VAES varsa 4 × 256 bit, yoksa 8 × 128 bit (AES-NI). Seçim süreçte tektir, çekirdek türüne bağlı değildir. 1400 B'de VAES / AES-NI: P 100 / 191 ns, E 304 / 357 ns. VAES yalnızca E çekirdeğinde ve 64 B'nin altında geride kalır, en çok 3 ns (ölçüm, Bölüm 14). Turlar açık yazılır: g++ 11.4 `-O2`, tur döngüsünde yazmaçları her turda kopyalar ve E çekirdeğinde VAES'i 1400 B'de 1,6 kat yavaşlatır.
- NIA2: CMAC doğası gereği ardışıktır; farklı paketler 4'lü grup halinde iç içe işlenir (UP thread'i toplu çalışır).
- NIA1: 64 bit GF çarpımı, x86'da PCLMULQDQ, Arm'da PMULL ile.
- Yol, süreç açılırken işlemcinin özelliğine göre seçilir: VAES / AES-NI / Arm. **Karar:** işlemcide AES ve taşımasız çarpma komutu yoksa süreç açılışta iletiyle durur (`orin-nx.md` 1.2 ile aynı). Taşınabilir yol tabloya anahtarla erişir, bu erişim önbellekten izlenebilir; yalnızca `GSTACK_SIMD=scalar` istenince, testte kullanılır. Dört yol aynı testten geçer.
- Çekirdek arayüzü bölüntülü tamponu kabul etmez; paket tek bloktadır (9.1).

### 4.5 Yeniden kurma

`reestablishPDCP`, taşıyıcının güvenlik anahtarı her değiştiğinde `true`'dur ([331] `RadioBearerConfig`): RRC yeniden kurma ve anahtar yenileme (6.5, 6.8.6). Adımlar [323] 5.1.2:

| Taraf | SRB | UM DRB | AM DRB |
|---|---|---|---|
| Gönderici, COUNT | TX_NEXT = 0 | TX_NEXT = 0 | Korunur |
| Gönderici, SDU'lar | Tümü atılır | RLC'ye verilmiş olanlar kaybolur; SN'siz kuyruk korunur, varış sırasıyla gönderilir; `discardTimer` yeniden başlatılmaz | Onaylanmamış ilk SDU'dan başlayarak SN almış tüm SDU'lar aynı COUNT ile yeniden gönderilir |
| Gönderici, ROHC | — | Sıfırlanır, IR durumu, U-kipi | Yok (4.6) |
| Alıcı, bekleyenler | Atılır | `t-Reordering` durur; saklı SDU'lar başlık açılarak COUNT sırasıyla SDAP'a verilir | Korunur |
| Alıcı, durum | RX_NEXT = RX_DELIV = 0 | RX_NEXT = RX_DELIV = 0; ROHC sıfırlanır (NC, U-kipi) | Korunur |
| Anahtar | Yeni | Yeni | Yeni |

- Standartta UM için "SN almış ama alt katmana verilmemiş SDU" da yeniden gönderilir. Bizde SN, RLC'ye verilirken atandığından (4.2) bu küme boştur.
- **AM DRB'de yeniden gönderilen her SDU'nun MAC-I'si yeni anahtarla yeniden hesaplanır**; yalnızca şifreyi değiştirmek yetmez. Tampon yerinde işlenir: eski anahtarla çöz (CTR: aynı XOR; veri + MAC-I) → yeni anahtarla MAC-I → yeni anahtarla şifrele. 1400 bayt için 2,04 µs (hesap: 2·304 + 1430 ns, E çekirdeği, 4.4).
- Tamponu aynı anda RLC'nin okumaması 9.5'teki el sıkışmayla sağlanır.
- `statusReportRequired` ise alıcı PDCP durum raporu gönderir ([323] 5.4.1); gönderici, rapor geldiğinde henüz yeniden göndermediği SDU'lardan raporda alınmış görünenleri göndermez.

COUNT'un aynı anahtarla yinelenmesi yasaktır ([331] 5.3.1.2). TX_NEXT veya RX_NEXT 2^32 − 2^20'ye ulaşınca (karar) CP, UM DRB için AS anahtar yenilemesini başlatır, AM DRB'yi değiştirir (6.8.6). Eşiği yalnızca DRB'ler bildirir; SRB, saniyede 100 mesajla 2^32'ye 497 günde ulaşır (hesap). Eşik bir kez bildirilir; 2^32 − 1'de gönderici durur. Anahtar yenileme COUNT'u SRB ve UM DRB'de sıfırlar; AM DRB'de COUNT korunduğundan yenileme yetmez: 1 Gb/s ve 1400 baytta 2^32 paket 13,4 saat, eşikten sona kalan pay 11,7 s sürer (hesap).

### 4.6 Başlık sıkıştırma (ROHC)

**Gerekli mi?**

| Kaynak | Hüküm |
|---|---|
| [323] 5.7.2 | PDCP, üst katman yapılandırırsa ROHC kullanır; 3GPP ağ için zorunlu kılmaz |
| [306] 4.2.4 `supportedROHC-Profiles` | IMS sesi destekleyen UE 0x0000, 0x0001, 0x0002 profillerini destekler |
| [NG114] 4.2 | UE **ve ağ** ROHC'yi destekler; ses taşıyıcısında en az 0x0001 (RTP/UDP/IP) ve 0x0002 (UDP/IP), IPv4 ve IPv6 |

**Karar: ROHC gereklidir**, 5QI 1 DRB'sinde 0x0001 ve 0x0002 ile, IPv4 ve IPv6 için. Kapasite gerekçe değildir: IPv6/UDP/RTP başlığı 60 bayt, 20 ms'de bir = 24 kb/s (hesap), 20 MHz hücrenin UL hızının %0,16'sı. Kazanç kapsamadadır: 33 baytlık ses yükünde paket 93 bayttan 36 bayta iner (ölçüm: ortalama sıkıştırılmış başlık 3 bayt).

**Gerçekleme (karar):** [ROHC] librohc 2.3.0; LGPL-2.1, genel kitaplıktır. Ubuntu 22.04 deposunda yoktur; kaynağı `ExternalProject` ile derlenir (yalnızca `src/`; `configure` betiği testler için `libpcap` ister). `IHeaderCompressor` arkasındadır.

| Ölçüm (100 000 paket, IPv6 RTP, 33 bayt yük, CPU 2) | Sonuç |
|---|---|
| Sıkıştırma / açma | 458 / 251 ns |
| %5 kayıpla açılan paket | Alınanların tamamı, içerik aynı |
| Bellek ayırma | Yalnızca bağlam açılırken 16–17 kez; sonra paket başına 0 |

- `ran-up`'ta bellek ayırma yasaktır (`platform.md` 8.2): kitaplık, `malloc`/`calloc`/`free` adları açılışta ayrılmış bölgeye yönlendirilerek derlenir.
- `maxCID` = min(15, UE `maxNumberROHC-ContextSessions`). UE 0x0001 bildirmiyorsa `notUsed`.
- Sıra: sıkıştırma → bütünlük → şifreleme; almada tersi. SDAP başlığı sıkıştırılmaz ([323] 5.7.4, 5.7.5).
- Araya giren ROHC geri bildirimi, SN'siz ve şifresiz PDCP Control PDU'dur ([323] 5.7.6, 6.2.3.2).
- PDCP yeniden kurulunca bağlamlar sıfırlanır; `drb-ContinueROHC` kullanılmaz.

---

## 5. SDAP

- DL başlığı: RDI | RQI | QFI(6); UL başlığı: D/C | R | QFI(6) ([37324] 6.2.2).
- **Karar:** DL başlığı yok (`sdap-HeaderDL = absent`): yansıtmalı eşleme ve QoS kullanılmaz; 1 bayt ve UE işi azalır. UL başlığı var: varsayılan DRB'de zorunludur ([37324] 5.2.1).
- DL: GTP-U PDU Session Container'daki QFI → DRB tablosu (64 girişli dizi). Eşlemesi olmayan QFI → varsayılan DRB.
- **Başlığı yazan ve kesen SDAP'tır**, PDCP yalnızca varlığını bilir: SDAP başlığı şifrelenmez ([323] 5.8) ve sıkıştırılmaz ([323] 5.7.4), bütünlüğe girer (4.2). Bu yüzden iki yönün başlık bilgisi `PdcpConfig`'te de vardır; DRB kurulduktan sonra değişmez ([331] `SDAP-Config`). DL başlığı bugün yazılmaz, arayüz destekler.
- UL: SDAP başlığındaki QFI, izin verilen kümede ise GTP-U'ya yazılır; değilse paket atılır, sayaç artar.
- Akış bırakılana kadar ilk eşlendiği DRB'de kalır; Modify akışı taşımaz (karar). Sıralama gerekmez, UL uç işaretçisi (End-Marker, [37324] 6.2.3) sayılır ve atılır.

DRB seçimi (karar): PDU oturumu başına bir SDAP varlığı ve bir varsayılan DRB. GBR akış (5QI 1, 2) her zaman kendi DRB'sini alır ve başka akışla paylaşmaz ([NG114] 4.3.1). 5QI 5'in kendi AM DRB'si vardır. Diğer non-GBR akış, oturumda aynı öncelik düzeyinde DRB varsa ona, yoksa yeni DRB'ye eşlenir. Tek akışlı ve varsayılan olmayan DRB'de `sdap-HeaderUL = absent`; QFI, DRB'den bilinir. UE başına en çok 16 DRB: UE'nin desteklemek zorunda olduğu sayı ([306] 8). Aşılırsa akış `radio-resources-not-available` ile reddedilir.

---

## 6. RRC

### 6.1 MIB ve SIB1

Eksik MIB veya SIB1 hücreyi yasaklı yapar ([331] 5.2.2.5); ikisi zorunludur.

| MIB alanı | Değer |
|---|---|
| `subCarrierSpacingCommon` | scs30or120 |
| `systemFrameNumber` | 0; L1 yazar (2.5) |
| `ssb-SubcarrierOffset` | k_SSB 4 LSB (`phy.md` 1.3) |
| `dmrs-TypeA-Position` | pos2 |
| `pdcch-ConfigSIB1` | CORESET0 indeksi (`phy.md` 2.2) + `searchSpaceZero` 0 |
| `cellBarred` | notBarred |
| `intraFreqReselection` | allowed |

**SIB1, alan alan** ([331] 6.2.2, 6.3.2). Örnek hücre: `dl_carrier_center_arfcn` = 632628 (3489,42 MHz), GSCN 7839, `ssb_arfcn` = 632640. Tek değer iki bant genişliğinde ortaktır.

| Alan | 20 MHz (51 PRB) | 40 MHz (106 PRB) | Dayanak |
|---|---|---|---|
| **cellSelectionInfo** `q-RxLevMin` | −65 (−130 dBm) | | karar: hücre seçimini kısıtlamaz |
| **cellAccessRelatedInfo** `plmn-IdentityInfoList` | PLMN, TAC, `cellIdentity`, `cellReservedForOperatorUse = notReserved` | | yapılandırma |
| **downlinkConfigCommon** `frequencyBandList` | {78} | | — |
| `offsetToPointA` | 32 | 86 | hesap, aşağıda |
| `scs-SpecificCarrierList` | {`offsetToCarrier` 0, kHz30, 51} | {0, kHz30, 106} | `phy.md` 1.3 |
| `initialDownlinkBWP` `locationAndBandwidth` | 13750 | 28875 | hesap: 275·(N_RB − 1) |
| `subcarrierSpacing` | kHz30 | | — |
| `pdcch-ConfigCommon` | `searchSpaceSIB1` 0, `pagingSearchSpace` 0, `ra-SearchSpace` 1. `controlResourceSetZero` ve `searchSpaceZero` yazılmaz: sistem bilgisinde yasaktır, UE onları MIB'den alır | | 2.5; [331] `PDCCH-ConfigCommon`, Cond InitialBWP-Only |
| `commonSearchSpaceList` | {id 1, CORESET 0, `sl1`, sembol 0, AL4 `n1`, AL8 `n1`, DCI 0_0/1_0} | | 2.4 |
| `pdsch-TimeDomainAllocationList` | {tip A, SLIV 40}, {tip A, SLIV 57} | | hesap: (S 1, L 13), (S 1, L 5); 2.2 |
| `bcch-Config.modificationPeriodCoeff` | n2 (periyot 2 · 128 = 256 çerçeve = 2,56 s) | | karar |
| `pcch-Config` | `defaultPagingCycle` rf128, `nAndPagingFrameOffset` halfT: 0, `ns` one | | 2.5 |
| **uplinkConfigCommon** `scs-SpecificCarrierList` | {0, kHz30, 51} | {0, kHz30, 106} | — |
| `initialUplinkBWP` `locationAndBandwidth`, `subcarrierSpacing` | 13750, kHz30 | 28875, kHz30 | — |
| `rach-ConfigGeneric` `prach-ConfigurationIndex` | 100 | | `phy.md` 3.2 |
| `msg1-FDM`, `msg1-FrequencyStart` | one, 4 | | 2.13 |
| `zeroCorrelationZoneConfig` | 14 | | `phy.md` 3.2 |
| `preambleReceivedTargetPower` | −104 dBm | | hesap, aşağıda |
| `preambleTransMax`, `powerRampingStep` | n10, dB4 | | karar |
| `ra-ResponseWindow` | sl20 | | 2.6 |
| `ssb-perRACH-OccasionAndCB-PreamblesPerSSB` | one: n64 | | tek SSB; tüm öndiziler çekişmeli |
| `ra-ContentionResolutionTimer` | sf64 | | 2.6 |
| `prach-RootSequenceIndex` | l139: yapılandırma, varsayılan 1 | | `phy.md` 3.2: 22 ardışık kök |
| `msg1-SubcarrierSpacing` | kHz30 | | L = 139'da zorunlu |
| `restrictedSetConfig` | unrestrictedSet | | — |
| `pusch-TimeDomainAllocationList` | K2 = 1…8, tip A, SLIV 27 | | hesap: (S 0, L 14); 2.2 |
| `p0-NominalWithGrant` | −96 dBm | | hesap, aşağıda |
| `pucch-ResourceCommon` | 1 | | 2.13 |
| `pucch-GroupHopping` | neither (`hoppingId` yok: PCI kullanılır) | | karar |
| `p0-nominal` | −100 dBm | | hesap, aşağıda |
| `timeAlignmentTimerCommon` | ms10240 | | 2.10 |
| `n-TimingAdvanceOffset` | n25600 | | [133] Tablo 7.1.2-2 |
| `ssb-PositionsInBurst` | `inOneGroup` 10000000 | | tek SSB |
| `ssb-PeriodicityServingCell` | ms20 | | 2.5 |
| `tdd-UL-DL-ConfigurationCommon` | kHz30; ms5, 7 slot + 6 sembol DL, 2 slot + 4 sembol UL | | 2.2 |
| `ss-PBCH-BlockPower` | −28 dBm | −31 dBm | hesap, aşağıda |
| **ue-TimersAndConstants** | t300 ms1000, t301 ms1000, t310 ms1000, n310 n10, t311 ms3000, n311 n1, t319 ms1000 | | karar |

Bilinçli olarak yazılmayanlar: `p-Max`, `msg3-DeltaPreamble` (yoksa 0 dB, [213] 7.1.1), `msg3-transformPrecoder` (CP-OFDM), `totalNumberOfRA-Preambles` (yoksa 64), UL `frequencyBandList` ve `absoluteFrequencyPointA` (TDD), `uac-BarringInfo` (engelleme yok), `si-SchedulingInfo` (aşama 1; aşama 2: SIB2, `searchSpaceOtherSystemInformation` = 1), `ims-EmergencySupport` (6.8.5).

İki SIB1 de 87 bayttır (696 bit ≤ 2976); SIB2 çizelgesiyle 92 bayt. pycrate ile kodlandı, `rrc/codec` bayt düzeyinde aynısını üretir (`tests/vectors/rrc`).

**Frekans alanları** (hesap; bağıntılar `phy.md` 1.3). Δ = `ssb_arfcn` − 240 − `dl_point_a_arfcn`; c = ⌊Δ/24⌋; `offsetToPointA` = 2c; k_SSB = Δ − 24c.

| | `dl_point_a_arfcn` | Δ | c | `offsetToPointA` | k_SSB | CORESET0 ilk PRB = c − 16 |
|---|---|---|---|---|---|---|
| 20 MHz | 632016 | 384 | 16 | 32 | 0 | 0 |
| 40 MHz | 631356 | 1044 | 43 | 86 | 12 | 27 |

- `offsetToPointA` çift olmalıdır: 15 kHz'lik RB ile verilir, ama en düşük RB `subCarrierSpacingCommon` = 30 kHz ızgarasındadır ([211] 4.4.4.2).
- GSCN seçim koşulu: 0 ≤ c − ofset ve c − ofset + 48 ≤ N_RB; ofset 12, 14, 16 = CORESET0 indeksi 10, 11, 12 ([213] Tablo 13-4). 20 MHz'te c yalnızca 12…19 olabilir. Koşul tutmuyorsa hücre açılmaz (yapılandırma hatası).

**Güç alanları** (hesap). Gürültü: N(B) = −174 + 10·log10(B) + NF; NF = 10 dB (karar; kart ölçülünce yapılandırmayla değişir).

| Alan | Formül | Sonuç |
|---|---|---|
| `ss-PBCH-BlockPower` | P_anten − 10·log10(12·N_RB); P_anten = toplam ortalama çıkış gücü, örnekte 0 dBm; tüm RE'ler eşit EPRE | −27,9 / −31,0 dBm |
| `preambleReceivedTargetPower` | Alınan öndizi gücü = değer + DELTA_PREAMBLE (A2, μ = 1: 5 + 3 = 8 dB, [321] 7.3). N(139·30 kHz) = −97,8 dBm | −96 dBm → SNR 1,8 dB; kaçırılırsa 4 dB'lik adımlar |
| `p0-NominalWithGrant` | PRB başına alınan güç = P0 + 10·log10(2^μ) ([213] 7.1.1, α = 1). N(360 kHz) = −108,4 dBm | −93 dBm → SNR 15,4 dB |
| `p0-nominal` | aynı ([213] 7.2.1) | −97 dBm → SNR 11,4 dB |

Msg3 gücünde P0 = `preambleReceivedTargetPower` ([213] 7.1.1): PRB başına −101 dBm, SNR 7,4 dB (hesap). `preambleReceivedTargetPower`, `p0-NominalWithGrant` ve `p0-nominal` çift sayı olmalıdır ([331] 6.3.2). Yanlış `ss-PBCH-BlockPower`, UE'nin yol kaybı kestirimini aynı miktarda kaydırır; P_anten kart çıkışında ölçülerek yapılandırılır.

- SIB1 ve SI mesajı en çok 2976 bittir ([331] 5.2.1).
- SIB2 (yeniden seçme parametreleri), boştaki UE'nin sakladığı SIB'ler arasındadır ([331] 5.2.2.1). SI çizelgeleyicisi baştan `si-WindowLength` ve periyotla geneldir; SIB2 yayını yapılandırmayla açılır.
- SIB1 içeriği değişirse Short Message'ın 1. biti (en anlamlı bit), `systemInfoModification` = 1 yapılır ([331] Tablo 6.5-1); P-RNTI'li DCI 1_0 ile bir değişiklik periyodu boyunca her PO'da yayınlanır, yeni içerik sonraki periyot sınırında başlar ([331] 5.2.2.2.2). Sınıra `defaultPagingCycle`'dan az kaldıysa duyuru sonraki periyodun başında başlar, içerik onun sonunda geçer (en geç 384 çerçeve = 3,84 s; hesap: 128 + 256); bu arada gelen değişiklik aynı sınırda geçer.

### 6.2 SRB'ler

| SRB | LCID | Kanal | Güvenlik |
|---|---|---|---|
| SRB0 | — | CCCH, TM | Yok |
| SRB1 | 1 | DCCH, AM | SMC'den sonra |
| SRB2 | 2 | DCCH, AM | Her zaman |

NAS (`DL/ULInformationTransfer`), SRB2 kurulana kadar SRB1'den, kurulduktan sonra yalnızca SRB2'den gider ([331] 4.2.2). SRB2 askıdayken (yeniden kurma) DL NAS bekletilir ([331] `DLInformationTransfer`). Taşıyıcı kurma/değiştirme/silmeyle birlikte giden NAS, RRCReconfiguration içinde SRB1'dedir.

Varsayılan SRB parametreleri [331] 9.2.1'dedir (3.6). SRB1 RRCSetup'ta, SRB2 ilk DRB ile aynı RRCReconfiguration'da kurulur: SRB2 ve en az bir DRB birlikte yapılandırılmalıdır, tüm DRB'ler bağlantı bırakılmadan kaldırılamaz ([331] 5.3.1.1). Bu yüzden yalnızca kaydı olan UE SRB1'de kalır.

Son oturum bitince UE DRB'sini tutar ([331] 5.3.1.1), gNB onsuz sürer. 1 s içinde yeni oturum gelmezse UE CONTEXT RELEASE REQUEST (`release-due-to-ngran-generated-reason`) gider; UE'den gelen NAS süreyi baştan başlatır (karar).

### 6.3 Gerçek telefonun bağlanma sırası

| # | Yön | Mesaj | Kanal | gNB işlemi |
|---|---|---|---|---|
| 1 | DL | SSB / MIB | BCCH-BCH | — |
| 2 | DL | SIB1 | BCCH-DL-SCH | — |
| 3 | UL | Msg1 | PRACH | TA, RA-RNTI |
| 4 | DL | Msg2 RAR | DL-SCH | TC-RNTI, Msg3 izni |
| 5 | UL | RRCSetupRequest | CCCH, LCID 52 | UE bağlamı; `ue-Identity`, `establishmentCause` |
| 6 | DL | RRCSetup + CR CE | CCCH | SRB1, CellGroupConfig (CORESET 1, SS 2, PUCCH, SR, CSI, SRS, TAG) |
| 7 | UL | RRCSetupComplete | SRB1 | `selectedPLMN-Identity`, `ng-5G-S-TMSI`, `registeredAMF`, `s-NSSAI-List`, NAS |
| 8 | N2→ | INITIAL UE MESSAGE | NGAP | RAN UE NGAP ID, NAS, konum, neden |
| 9 | ↔ | NAS kimlik doğrulama, NAS SMC | DL/ULInformationTransfer ↔ DL/UL NAS TRANSPORT | Saydam taşıma |
| 10 | N2← | INITIAL CONTEXT SETUP REQUEST | NGAP | K_gNB, güvenlik yetenekleri, GUAMI, Allowed NSSAI, NAS |
| 11 | DL | SecurityModeCommand | SRB1 | NIA/NEA seçimi; yalnızca bütünlük |
| 12 | UL | SecurityModeComplete | SRB1 | Bütünlüklü, şifresiz; UL şifre çözme bundan sonra |
| 13 | DL | UECapabilityEnquiry | SRB1 | `rat-Type nr`, n78 süzgeci |
| 14 | UL | UECapabilityInformation | SRB1 | Yetenek önbelleği |
| 15 | N2→ | UE RADIO CAPABILITY INFO INDICATION | NGAP | AMF saklar |
| 16 | N2→ | INITIAL CONTEXT SETUP RESPONSE | NGAP | — |
| 17 | ↔ | Registration Accept / Complete | DL/ULInformationTransfer, SRB1 | Saydam |
| 18 | UL | PDU session establishment request | ULInformationTransfer, SRB1 | Saydam |
| 19 | N2← | PDU SESSION RESOURCE SETUP REQUEST | NGAP | UPF TEID/adres, QoS akışları, AMBR, güvenlik politikası, NAS |
| 20 | DL | RRCReconfiguration | SRB1 | SRB2 + DRB + SDAP, 256QAM, `dedicatedNAS-MessageList` |
| 21 | UL | RRCReconfigurationComplete | SRB1 | DRB etkin; bundan sonra NAS SRB2'dedir (6.2) |
| 22 | N2→ | PDU SESSION RESOURCE SETUP RESPONSE | NGAP | gNB DL TEID, `securityResult` |
| 23 | ↔ | Kullanıcı verisi | DRB ↔ GTP-U | — |

Kaynak: [331] 5.3.3, 5.3.4, 5.3.5, 5.6.1, 5.7.1, 5.7.2; [413] 8.2.1, 8.3.1, 8.6.1–8.6.3, 8.14.1; [501] 6.7.4.

- INITIAL CONTEXT SETUP REQUEST PDU oturumları içeriyorsa adım 19–22 aynı akışta birleştirilir; ayrı RRCReconfiguration kurulur, yanıt tektir.
- Yetenek, AMF'den `UERadioCapability` ile gelmişse adım 13–15 atlanır.
- AS güvenliğinden önce yetenek sorulmaz ([501] 6.5.3).
- Adım 11'le yolda kesişen korumasız ULInformationTransfer, sırası korunarak AMF'ye iletilir (4.4); context kurulumu sürer.
- RRCSetup'ta ayrıca: TCI 0 (SSB, typeC; TRS için) ve TCI 1 (TRS, typeA; CORESET 1 ve CQI kaynağı için). RLM kaynağı SSB 0'dır; verilmezse UE, CORESET 1'in TCI'sındaki TRS'i izler ([213] 5). `csi-ReportingBand`: 7 alt bant, hepsi (24 PRB'den genişte zorunlu). PDCCH, PDSCH ve PUSCH karıştırma kimlikleri açıkça yazılır; ortak arama uzayındaki 1_0/0_0'ın verisinde yine PCI, DMRS'inde `scramblingID0` geçerlidir ([211] 6.3.1.1, 7.3.1.1, 7.4.1.1.1).
- Yeniden kurmadan sonraki ilk RRCReconfiguration, SRB1'e `mac-LogicalChannelConfig` verir: UE SRB1'i 9.2.1'e döndürmüştür, orada `schedulingRequestID` yoktur ([331] 5.3.7.4).

UE'nin RRC işlem süresi üst sınırları ([331] Tablo 12.1-1): Setup, Reconfiguration, Reestablishment 10 ms; SMC 5 ms; UE capability 80 ms. gNB, UE yanıtı için bu sürelerden önce UL izni vermez.

### 6.4 Yordamlar

| Yordam | Ayrıntı |
|---|---|
| Setup | UE bağlamı yoksa RRCSetup; kaynak yoksa RRCReject |
| Security Mode | K_gNB → K_RRCenc, K_RRCint, K_UPenc, K_UPint ([501] A.8): KDF(K_gNB; FC = 0x69, P0 = tür ayırıcı (sırasıyla 0x03, 0x04, 0x05, 0x06), L0 = 0x0001, P1 = algoritma kimliği (4 LSB; 0, 1, 2, 3), L1 = 0x0001); çıktının 128 LSB'si kullanılır. DL şifreleme SMC gönderildikten sonra, UL şifre çözme SMComplete'ten sonra başlar ([501] 6.7.4). SMFailure → INITIAL CONTEXT SETUP FAILURE |
| UE Capability | Bölütlenmiş yanıt (`ULDedicatedMessageSegment`) çözülür; yetenek ham bayt olarak saklanır, kullanılan alanlar `UeCapabilities` yapısına çıkarılır |
| Reconfiguration | Delta yapı: önceki yapılandırma ile fark gönderilir; `reestablishPDCP` = `true`, taşıyıcının anahtarı her değiştiğinde: RRC yeniden kurma sonrası ilk mesaj ve anahtar yenileme (4.5, 6.8.6); `reestablishRLC` aynı durumlarda verilir |
| Release | `RRCRelease`; `suspendConfig` yok (RRC_INACTIVE yok). RLC onayı (`L2Event::SrbDelivered`) veya 100 ms sonra bağlam silinir |
| Reestablishment | 6.5 |
| UL/DL Information Transfer | NAS saydam. Güvenlikten önce de SRB1'de gider |

Kullanılmayanlar (ilk sürüm): Counter Check (isteğe bağlıdır, [501] 6.13; COUNT sınırında anahtar yenilenir, 4.5), RRC_INACTIVE, hücreler arası handover (hücre içi anahtar yenileme vardır, 6.8.6), ölçüm yapılandırması, CA, DC, SUL, MBS, sidelink. Çağrılırsa NGAP'te uygun başarısızlık nedeni döner.

Eylemsizlik: UP thread'i son veri zamanını saniyede bir bildirir. `inactivity_timer` (varsayılan 10 s, karar) dolunca `UE CONTEXT RELEASE REQUEST` (`user-inactivity`). GBR akışı olan UE'de sayaç durur.

UE başına onaylanmamış 16 DL mesajının son yeri RRCRelease'indir; bekleyen DL NAS atılır ve sayılır.

SMC veya RRCReestablishment yanıtlanmadan bırakma gelirse RRCRelease, yanıtı ya da 1 s'lik koruma süresinin sonunu bekler (karar): UE yeni anahtara geçmeden şifreli mesajı çözemez, iki mesaj aynı TB'de de gelebilir. SecurityModeFailure'dan sonra RRCRelease korumasız gider.

### 6.5 Yeniden kurma

Önkoşul: AS güvenliği etkin, SRB2 ve en az bir DRB kurulu ([331] 5.3.7.1). Aksi halde UE RRC_IDLE'a gider.

1. RRCReestablishmentRequest (SRB0): eski `c-RNTI`, `physCellId`, `shortMAC-I`, neden.
2. gNB eski bağlamı (c-RNTI, PCI) ile bulur. shortMAC-I = MAC-I'nin 16 LSB'si; girdi VarShortMAC-Input, tüm COUNT/BEARER/DIRECTION bitleri 1, anahtar eski K_RRCint ([331] 5.3.7.4, [501] 6.11).
   Anahtar yenileme sürerken iki anahtar kümesi tutulur; istekteki `c-RNTI` hangisini seçeceğini belirler (9.5). Eski C-RNTI ve K_gNB, yeniden kurmada da RRCReestablishmentComplete'e kadar tutulur: yanıt kaybolursa UE aynı kimlikle yeniden ister (9.5, "Yinelenen istek").
3. Doğruysa eski UE'nin MAC bağlamı yeni C-RNTI'ye taşınır (`QuiesceBearers.rnti`, 9.5); değilse veya bağlam yoksa RRCSetup'a düşülür.
4. K_gNB* = KDF(K_gNB; FC = 0x70, P0 = PCI, L0 = 0x0002, P1 = ARFCN-DL, L1 = 0x0003) ([501] A.11). ARFCN-DL, hedef hücrenin SSB'sinin mutlak frekansıdır ([300] 13.3): `ssb_arfcn` (örnekte 632640), taşıyıcı merkezi değil. Tek hücrede yatay türetme; NCC = 0 ([501] 6.9.2.1.1).
5. RRCReestablishment (SRB1): `nextHopChainingCount`; yeni anahtarla bütünlüklü, şifresiz ([331] 5.3.7). Yinelenen isteğin yanıtı, `rrc-TransactionIdentifier` dahil, ilkiyle bayt bayt aynıdır (9.5).
6. RRCReestablishmentComplete.
7. RRCReconfiguration: SRB2 ve DRB'ler için `reestablishPDCP`, `reestablishRLC`; ilk yeniden yapılandırmada tam CellGroupConfig (SR, CSI, SRS kaynakları dahil).

**Yapılandırması bırakılmış UE** (adım 3–7): yalnız 0_0 ve 1_0 alır. Onaylar (slotta tek bit, ortak kaynak) UL slotu 8'e, izinler 9'a gider. CSI-RS slotlarında PDSCH yoktur, TB ≤ 2976 bit'tir. SR'ı olmadığından son izinden 20 slot sonra 128 bayt izin alır.

Taşıyıcılar, istek alınır alınmaz 9.5'teki el sıkışmayla durdurulur; DRB'ler ve SRB2, adım 7'nin Complete'iyle yeniden çizelgelenir.

Yanıtsız RRCReconfiguration'ın eklediği DRB'ler bırakılır; istek, yeniden kurmadan sonraki ilk mesajda yeni kimlikle yinelenir. SRB2 henüz yoksa UE isteği uygulamıştır, kurulum tamamlanmış sayılır. Neden `reconfigurationFailure` ise kurma veya değiştirme isteği başarısızdır.

Yanıtsız mesaj DRB silmişse ve yinelenemiyorsa bağlantı bırakılır. Taşıyıcıları askıdaki UE'nin DRB'si kalmazsa da bırakılır. İlk RRCReconfiguration'dan önce DRB kalmazsa ran-slot'a yapılandırma yazılmaz: UE'nin yapılandırması yoktur, `ActivateConfig` onu varmış gibi çizelgeletirdi.

### 6.6 UE bağlamı ve durum makinesi

| Durum | Giriş | Çıkış |
|---|---|---|
| `SetupSent` | RRCSetup gönderildi | SetupComplete → `Connected`; sf64 + 1 s → silinir |
| `Connected` | SRB1 etkin, güvenlik yok | ICS Request → `SecurityPending`; UE Context Release Command → `Releasing` |
| `SecurityPending` | SMC gönderildi | SMComplete → `CapabilityPending` |
| `CapabilityPending` | Enquiry gönderildi | Bilgi → `Secured` |
| `Secured` | AS güvenliği, DRB yok | PDU session setup → `ReconfigPending` |
| `ReconfigPending` | RRCReconfiguration gönderildi | Complete → `Active` |
| `Active` | ≥ 1 DRB | Yeni reconfiguration → `ReconfigPending` |
| `ReestablishWait` | Yeniden kurma isteği doğrulandı, RRCReestablishment gönderildi (6.5) | Complete → RRCReconfiguration, `ReconfigPending`; süre dolar → `Releasing` |
| `Releasing` | RRCRelease gönderildi ya da UE'nin yanıtını bekliyor (6.4) | RLC onayı / 100 ms → silinir |

Kurallar:
- Bir UE'de aynı anda en çok bir bekleyen RRC işlemi vardır. `rrc-TransactionIdentifier` 0…3 dönüşümlüdür (istisna: yinelenen RRCReestablishment, 6.5); yanıt kimliği eşleşmezse mesaj atılır. Yeni istekler kuyruğa girer.
- Her bekleyen durumun koruma süresi vardır (varsayılan 1 s, karar). Dolarsa UE serbest bırakılır.
- Beklenmeyen mesaj durumu değiştirmez; sayaç + günlük.
- **Bağlantı kopması durum değil, bayraktır** (karar): `RadioLinkFailure` UE'nin durumunu değiştirmez, bayrağı koyar ve 5 s'lik zamanlayıcıyı başlatır (2.12). Durum olsaydı, `ReconfigPending`'de kopan UE kurtulunca hangi yanıtın beklendiği bilinmezdi. `StopCell` her UE için aynısını yapar.

  | Bayrak varken | İşlem |
  |---|---|
  | Yeni istek (NGAP, NAS, GBR, yenileme) | Kuyruğa girer; yeni RRC yordamı başlatılmaz. `ContextReleaseCommand` hemen işlenir |
  | Bekleyen yordam | Durumu ve RLC'deki mesajı kalır; 1 s'lik koruma süresi durur, kurtulunca baştan başlar. Yoksa UE 5 s'den önce, 1 s'de bırakılırdı. Yordamın başından toplam 10 s geçerse UE bırakılır: yinelenen kopmalar yordamı açık tutamaz |
  | `Releasing`'in 100 ms'si, yenilemenin 5 s'si (9.5) | Durmaz |
  | UE'den gelen SRB mesajı | Olağan işlenir: `ul_srb`, `RadioLinkRecovered`'dan önce okunur (10.2) |
  | `RadioLinkRecovered` | Bayrak kalkar, zamanlayıcı durur, kuyruk sürer |
  | Yeniden kurma isteği | Bayrak kalkar; yanıtı beklenen yordam 6.5'e göre yeniden başlar |
  | 5 s doldu | `UEContextReleaseRequest`; `RemoveUe` yazıldıktan sonra gelen `RadioLinkRecovered`, eski `generation` ile düşer |

- **Eskimiş kopma olayı atılır** (karar):
  - `epoch`'u, CP'deki SRB1'in etkin `epoch`'undan eski olan `RadioLinkFailure` (mod 2^16 karşılaştırılır). SLOT onu yeniden kurmanın `QuiesceBearers`'ını okumadan yazmıştır; o komut kopmayı olaysız bitirir (2.12). Bayrak konsaydı kalkmaz, sağlam UE 5 s sonra bırakılırdı.
  - `StopCell` yazıldıktan sonra `CellState {running = false}` okunana kadar gelen `RadioLinkFailure` ve `RadioLinkRecovered`: Stop'tan öncedir. `RadioLinkRecovered` işlenseydi bayrak kalkar, SLOT ise UE'yi yanıtsız bırakırdı.
- `StopCell` yazıldıktan sonra hücre yeniden çalışana kadar okunan `UlCcch` atılır: yanıt 1 s'lik koruma süresini başlatırdı, UE ise hücreyi 3 s (`t311`) arar.

UE bağlamı alanları: `ue_index`, C-RNTI, kopma bayrağı ve zamanı, RAN UE NGAP ID, AMF UE NGAP ID, 5G-S-TMSI, GUAMI, AMF ilişkisi ve akış numarası, durum, RRC kuyruğu, K_gNB, NCC, NH, seçilen algoritmalar, UE güvenlik yetenekleri, radyo yetenekleri, güncel CellGroupConfig ve RadioBearerConfig, PDU oturumları (`id`, S-NSSAI, AMBR, UL TEID/adres, DL TEID, DRB'ler, QFI eşlemesi, güvenlik sonucu), UE-AMBR, PUCCH dizini u (2.13), UE başına `epoch` sayacı ve LCID başına son değeri (9.5), K_gNB başına kullanılmış `drb-Identity` kümesi (6.8.6), yenileme veya yeniden kurma sürerken eski K_gNB, NCC, K_RRCint ve C-RNTI (9.5).

### 6.7 UP güvenlik politikası

SMF, `SecurityIndication` ile bütünlük ve gizliliği required / preferred / not-needed olarak bildirir ([413] 9.3.1.27). Required karşılanamazsa oturum `up-integrity-protection-not-possible` / `up-confidentiality-protection-not-possible` ile reddedilir ([501] 6.6.1). Bilgi yoksa: gizlilik açık, bütünlük kapalı (karar). UP güvenliği RRCReconfiguration ile DRB başına etkinleşir ([501] 6.6.2); aynı oturumun DRB'leri aynı politikayı alır. NEA0 veya NIA0 seçiliyken o korumayı `required` isteyen oturum reddedilir.

**Bütünlüklü azami hız:** `SecurityIndication`, UL ve DL için ayrı `Maximum Integrity Protected Data Rate` taşıyabilir: 64 kb/s veya UE azami hızı ([413] 9.3.1.103). gNB değeri saklar ve bütünlük uygulanıyorsa zorlar ([413] 8.2.1.2). Sınır UE'nin tüm bütünlüklü DRB'lerinin toplamınadır ([413] 9.3.1.103): UP, UE ve yön başına bir jeton kovası tutar. Kovanın derinliği max(9007 B, 20 ms · hız)'dır. Kova boş değilken sırası gelen DRB en az 9007 bayt gönderebilir, fazlası borç yazılır; yoksa küçük paketli bir DRB, UE'nin büyük paketli DRB'sini aç bırakırdı. DL'de `pump` kovayla sınırlanır; UL'de MAC izin boyutu bu DRB'lerin LCG'leri için aynı hızla sınırlanır. Sınır 64 kb/s ise ve oturumda GFBR'si bunu aşan akış varsa akış `radio-resources-not-available` ile reddedilir (karar).

### 6.8 IMS ve VoNR için taşıyıcılar

IMS'in kendisi (CSCF, SIP, medya, çağrı akışı) `ims.md`'dedir. Burada yalnızca RAN'ın taşıyıcı ve gösterge işleri vardır. NG-RAN, 5QI'si ses ve IMS sinyalleşmesine uygun QoS akışlarını taşıyarak IMS sesini destekler ([300] 16.2.0).

#### 6.8.1 Oturum ve DRB düzeni

| PDU oturumu | Akış | DRB | RLC | Kuran |
|---|---|---|---|---|
| Veri (`internet`) | 5QI 9 | Varsayılan DRB | AM | PDU Session Resource Setup |
| IMS (`ims`) | 5QI 5 | Varsayılan DRB | AM | PDU Session Resource Setup |
| IMS | 5QI 1 | Ayrı DRB, çağrı süresince | UM | PDU Session Resource Modify |
| IMS | 5QI 2 | Ayrı DRB, görüntü süresince | UM | PDU Session Resource Modify |

Kaynak: [NG114] 4.3.1, 4.3.3, 4.5.1.1, 4.5.2, 4.5.3. Eşzamanlı ses akışları tek 5QI 1 akışında taşınır ([NG114] 4.5.2).

- Her oturumun kendi SDAP varlığı, UL/DL tüneli, UP güvenlik politikası ve AMBR'si vardır. Aynı QFI farklı oturumlarda ayrı akıştır; anahtar `(pdu_session, qfi)`'dir.
- Bir NGAP mesajındaki birden çok oturum tek RRCReconfiguration'da kurulur; sonuç oturum ve akış başına ayrı bildirilir.
- gNB için oturum tipi (IPv4, IPv6, IPv4v6) saydamdır; yalnızca ROHC iki sürümü de çözer.

#### 6.8.2 Taşıyıcı parametreleri

| Parametre | 5QI 5 | 5QI 1 | 5QI 2 |
|---|---|---|---|
| RLC | AM, 18 bit, 3.6 değerleri | `um-Bi-Directional`, `size6` | `um-Bi-Directional`, `size12` |
| `t-Reassembly` | ms35 | ms35 | ms35 |
| PDCP SN | 18 bit | 12 bit | 12 bit |
| `discardTimer` | infinity ([NG114] 4.3.1) | ms75 (≤ AN PDB 80) | ms100 (≤ AN PDB 130) |
| `t-Reordering` | ms80 | ms40 | ms40 |
| ROHC | yok | 0x0001, 0x0002 | yok |
| UL `priority` | 4 | 5 | 6 |
| `prioritisedBitRate` | kBps8 | GFBR_UL'yi karşılayan en küçük değer | aynı |
| `bucketSizeDuration` | ms100 | ms100 | ms100 |
| LCG | 1 | 2 | 3 |

- SRB1 1, SRB2 3 ([331] 9.2.1); veri DRB'leri 8 ve üstü.
- `t-Reassembly` ve `t-Reordering` UM'de 21 ms'lik HARQ süresini aşar (hesap, 2.4.1). 2.4.1'deki istisnada (DL, 8 iletim, 49 ms) aşmaz; 35 ms'den geç gelen bölüt kayıp sayılır.
- `um-WithShortSN`, `um-WithLongSN` ve PDCP `shortSN` UE'de zorunludur ([306] 4.2.4, 4.2.5).

#### 6.8.3 Akış ekleme, değiştirme, silme

PDU SESSION RESOURCE MODIFY ([413] 8.2.3, 9.3.4.3, 9.3.4.4):

| Adım | Ekleme (çağrı başı) | Silme (çağrı sonu) |
|---|---|---|
| 1 | `QosFlowAddOrModifyRequestList` alınır. GBR akışta `GBR QoS Flow Information` yoksa akış başarısızdır ([413] 8.2.3.4) | `QosFlowToReleaseList` alınır |
| 2 | Kabul denetimi (2.4.1), DRB ve LCID seçimi | DRB'yi içermeyen `ReconfigureUe` (SLOT): DL'i kapanır, UL alımı sürer |
| 3 | Yeni `epoch` ile önce `ReconfigureUe` (SLOT), sonra `AddDrb` (UP): gNB alıcıları hazır, DL kapalı (9.5) | — |
| 4 | RRCReconfiguration: `drb-ToAddModList`, `rlc-BearerToAddModList`, SDAP eşlemesi, `dedicatedNAS-MessageList` | RRCReconfiguration: `drb-ToReleaseList`, `rlc-BearerToReleaseList`, NAS |
| 5 | Complete → `ActivateConfig`, `ResumeBearers`: DL ve UL çizelgeleme başlar | Complete → `ActivateConfig`, yeni `epoch` ile `RemoveDrb` (UP), `RemoveBearers` (SLOT): DRB, RLC ve sayaçlar silinir (9.5) |
| 6 | MODIFY RESPONSE: başarılı ve başarısız akış listeleri | MODIFY RESPONSE |

- **Değiştirme:** aynı QFI için gelen öğe eskisinin tamamının yerine geçer ([413] 8.2.3.2). Yalnızca GFBR/MFBR değişirse çizelgeleyici güncellenir; UL PBR değişirse RRCReconfiguration da gönderilir. Akış DRB'sinde kalır (Bölüm 5). Yeni 5QI ya da ARP başka bir DRB gerektiriyorsa (RLC kipi değişiyor, akış GBR iken non-GBR ya da tersi oluyor, veya paylaşılan DRB'nin öncelik düzeyinden ayrılıyor) akış `not-supported-5QI-value` ile başarısız sayılır ve eski yapılandırmasında kalır (karar). Çekirdeğimiz bunu istemez: SMF kuralı 5QI ve ARP'si aynı akışa bağlar, yoksa yeni QFI açar (`core-network.md` 1.3).
- **NAS-PDU**, oturumdaki isteklerden en az biri başarılıysa UE'ye iletilir ([413] 8.2.3.2).
- **Başarısızlık:** başarısız akış veya oturum, istekten önceki yapılandırmasında kalır ([413] 8.2.3.2). UE, RRCReconfiguration'a yanıt vermezse 6.6 koruma süresi işler.
- **İki mesaj (karar):** eski ve yeni DRB'ler birlikte 16'yı aşarsa istek iki RRCReconfiguration'da yapılır, önce silinenler. İkincisi reddedilirse oturum değiştirilmiş sayılır, yeni akışlar başarısız bildirilir, NAS yine iletilir ([413] 8.2.3.2).
- **Varsayılan DRB** ve son DRB silinmez; oturum bırakılırsa tüm DRB'leri bırakılır. UE'de DRB kalmayacaksa bağlantı bırakılır (6.2).
- Süren çağrıda yapılandırma geçişi geri dönüş DCI'sıyla yapılır (2.4); ses kesilmez.
- gNB bir akışı kendisi bırakırsa PDU SESSION RESOURCE NOTIFY gönderir ([413] 8.2.4).
- Çağrı kurma hedefi: MODIFY REQUEST'ten MODIFY RESPONSE'a ≤ 50 ms (hedef; UE'nin 10 ms RRC süresi dahil).

#### 6.8.4 UE yetenekleri

| Yetenek | Kullanım | Kaynak |
|---|---|---|
| `voiceOverNR` (`ims-ParametersFRX-Diff`; genel ve FR1 kapsayıcısı) | VoNR yapılabilir mi | [306] 4.2.13 |
| `supportedROHC-Profiles`, `maxNumberROHC-ContextSessions` | 4.6 | [306] 4.2.4 |
| `um-WithShortSN`, `um-WithLongSN`, `shortSN` | 6.8.2 | [306] 4.2.4, 4.2.5 |
| `longDRX-Cycle` | 2.11 | [306] 4.2.6 |
| `recommendedBitRate`, `delayBudgetReporting` | Kaydedilir, kullanılmaz | [306], [300] 16.2.1 |

**UE Radio Capability Check** ([413] 8.14.2, [23502] 4.2.8a): AMF, "IMS voice over PS" göstergesini belirlemek için sorar. gNB, `voiceOverNR` ve 0x0001 profili varsa `supported`, yoksa `not-supported` döner. Yetenek istekte gelmişse o, yoksa UE'den alınan kullanılır. AS güvenliğinden önce alınan yetenek saklanmaz ve başka düğüme gönderilmez; güvenlikten sonra yeniden sorulur ([501] 6.5.3).

RAN destekli kodlayıcı uyarlaması (Recommended Bit Rate MAC CE, [300] 16.2.1.1) isteğe bağlı UE yeteneğidir; ilk sürümde yoktur.

#### 6.8.5 Yayın ve bağlantı göstergeleri

- "IMS voice over PS session" desteği SIB1'de yayınlanmaz; NAS'ta, AMF'nin Registration Accept'inde bildirilir ([300] 16.2.0, [23501] 5.16.3.2).
- SIB1'deki IMS alanları yalnızca acil çağrı içindir: `ims-EmergencySupport` (sınırlı hizmetteki UE'ye acil çağrı desteği) ve `eCallOverIMS-Support` ([300] 16.5.2, [331] SIB1). **Karar:** ilki yalnızca çekirdek acil oturumu desteklediğinde yapılandırmayla açılır; ikincisi yayınlanmaz.
- `uac-BarringInfo` yayınlanmadığından ses ve görüntü erişim kategorileri engellenmez.
- `establishmentCause` (mo-VoiceCall, mo-VideoCall, mt-Access) NGAP `RRC Establishment Cause`'a aynen geçer. Overload Start ve UE sınırında bu nedenler son reddedilenlerdir (karar).
- EPS/RAT geri dönüşü yoktur: LTE hücresi bulunmaz. Ses akışı kurulamazsa neden `radio-resources-not-available`'dır; `ims-voice-eps-fallback-or-rat-fallback-triggered` yalnızca geri dönüş başlatıldığında kullanılabilir ([413] 8.2.3.2).

#### 6.8.6 DRB kimliği ve anahtar yenileme

Aynı anahtar ve RB kimliğiyle COUNT yinelenemez; DRB'nin bırakılıp yeniden kurulması da buna girer ([331] 5.3.1.2). Her çağrı yeni DRB açtığı için bu kural VoNR'da normal işleyişte karşımıza çıkar.

- **Kimlik ayırma:** LCID = `drb-Identity` + 3 (karar). LCID en çok 32 olduğundan ([331] `maxLC-ID`) `drb-Identity` 1…29, LCID 4…32 kullanılır. K_gNB başına kullanılmış kimlikler tutulur; bırakılan kimlik, dolayısıyla LCID'si, aynı K_gNB altında yeniden verilmez. LCID'nin de korunması gerekir: DRB silinince MAC sıfırlanmaz, UE'nin UL HARQ tamponunda kalan eski PDU yeniden iletimle aynı LCID'deki yeni RLC varlığına girer (9.5'teki tarama bunu üretti). Yenileme ve yeniden kurma MAC'i iki tarafta sıfırladığından kimlikler o zaman boşalır.
- **Yenileme eşiği:** kullanılmamış kimlik < 4 (karar; bir görüntülü çağrı 2 kimlik ister) veya UM DRB'nin COUNT eşiği (4.5). Yenileme, etkin çağrı yokken yapılır; kimlik tamamen biterse çağrı sırasında da yapılır. UM DRB'nin COUNT'u tek çağrıda bitmez: 2^32 COUNT, 100 paket/s'de 497 gün, 1000 paket/s'lik görüntüde 50 gün sürer (hesap).
- **AM DRB'nin COUNT eşiği** (karar): anahtar yenilenmez, DRB aynı RRCReconfiguration içinde yeni bir `drb-Identity` ile değiştirilir: eskisi `drb-ToReleaseList`'te, yenisi aynı SDAP eşlemesi ve `defaultDRB` değeriyle `drb-ToAddModList`'tedir. BEARER değiştiği için aynı anahtarla COUNT 0'dan başlayabilir ([331] 5.3.1.2). Sıra 6.8.3'ün ekleme ve silme adımlarıdır; eski DRB, Complete'e kadar taşır, geçiş anında yoldaki paketler kaybolur. İki DRB Complete'e kadar birlikte durur ve aynı akışları taşır: iki LCID'yi de içeren `ReconfigureUe` → `AddDrb` (yeni) → RRCReconfiguration; Complete'te `ActivateConfig` → `ResumeBearers` (yeni) → eski LCID'yi içermeyen `ReconfigureUe` ve `ActivateConfig` → `RemoveDrb` → `RemoveBearers` (eski). Kullanılmamış kimlik kalmadıysa önce yenileme yapılır. 6.8.3'teki "varsayılan DRB silinmez" kuralı bu değiştirmeyi kapsamaz: oturum varsayılan DRB'siz kalmaz.
- **Yordam:** hücre içi handover ([501] 6.9.4.1, 6.9.4.5). RRCReconfiguration: `reconfigurationWithSync` (aynı hücre, yeni C-RNTI, `t304` = ms1000) + `masterKeyUpdate`; tüm SRB ve DRB'ler için `reestablishPDCP` ve `reestablishRLC`. `t304` seçimi (karar; [331] değer kümesi ms50…ms10000): başarısız bir RA denemesi en çok 10 + 10 + 64 = 84 ms'dir (PRACH periyodu + RAR penceresi + çekişme süresi), yani en az 11 deneme sığar (hesap). UE çekişmeli RA yapar; Msg3'teki C-RNTI MAC CE ile tanınır (2.6). MAC sıfırlanır, RLC ve PDCP yeniden kurulur, tüm RB'ler yeni anahtara geçer; gNB'nin geçiş anı ve `t304` dolması 9.5'tedir.
- `spCellConfigCommon` gönderilmez (Need M): hücre değişmediğinden `physCellId` ile `downlinkConfigCommon` zaten yasaktır (Cond HOAndServCellAdd) ve UE eldekini korur. `firstActiveDownlinkBWP-Id` ile `firstActiveUplinkBWP-Id` zorunludur (Cond SyncAndCellAdd). `smtc` da gönderilmez (Need S; alan PCell değişimi içindir). `smtc` ve ölçüm nesnesi yokken [133] 6.1.1.2.2'nin kesinti sınırı yalnız 5 ms SSB periyodunda geçerlidir; bizde 20 ms olduğundan süreyi `t304` = 1 s sınırlar.

| Tetik | Taban anahtar | `keySetChangeIndicator` | `nextHopChainingCount` |
|---|---|---|---|
| Yerel yenileme: kimlik veya COUNT eşiği ([501] 6.9.4.5) | Etkin K_gNB (yatay). NH tek hücrede oluşmaz: Path Switch ve N2 handover yoktur | false | Etkin K_gNB'nin NCC'si (0) |
| AMF: UE CONTEXT MODIFICATION REQUEST'te `Security Key` ([413] 8.3.4, [501] 6.9.4.4) | AMF'nin, son NAS SMC ile etkinleşen K_AMF'ten türettiği **yeni K_gNB** | true | 0 |

- İkinci satırda K_gNB* = KDF(yeni K_gNB; PCI, `ssb_arfcn`), yeni K_gNB doğrudan kullanılmaz: yordam hücre içi handover'dır ve aynı türetme adımları uygulanır ([501] 6.9.4.4, A.11). Yeni K_gNB'nin NCC'si 0'dır ([501] 6.9.2.2). UE, `true` görünce yeni K_gNB'yi K_AMF'ten kendisi türetir ([331] 5.3.5.7).
- Yenileme sürerken gelen `Security Key` kuyruğa alınır, ilk yordam bitince uygulanır. AMF tetikli yenileme `t304` ile başarısız olursa yeniden kurmadan sonra yinelenir. AMF tetikli yenileme, ilk denemeden başlayarak toplam 10 s içinde ya da 3 denemede tamamlanmazsa UE CONTEXT MODIFICATION FAILURE gönderilir (karar) ve bağlantı bırakılır: AMF yeni anahtarı kullanır, eskisiyle sürülemez. Yerel yenilemede sınır aynıdır, sonunda bırakma istenir.
- DRB'si olmayan UE'ye gelen `Security Key`, UE CONTEXT MODIFICATION FAILURE ile yanıtlanır: `reconfigurationWithSync` SRB2 ve en az bir DRB ister ([331] 5.3.5.2). Yeniden kurmadan sonra kimlik bitmişse aynı nedenle önce taşıyıcılar geri gelir, sonra anahtar yenilenir, istek ondan sonra yapılır.

---

## 7. NGAP ve GTP-U

### 7.1 SCTP

- Hedef port 38412, PPID 60 ([412] 7). İlişkiyi gNB başlatır.
- Akış 0: UE'ye bağlı olmayan sinyalleşme. Akış 1…N: UE'ler; akış = 1 + (RAN UE NGAP ID mod N). Bir UE tek akışta kalır ([412] 7). N, el sıkışmada verilen akış sayısı − 1.
- İki uç da her yönde 33 akış ister (karar): akış 0 ve 32 UE'nin her birine bir akış (`kMaxUe`, 10.1); bir UE'nin kaybolan paketi ötekileri bekletmez. `on_connected()` 2'den az akış bildirirse iki sinyalleşme türü ayrılamaz ([412] 7); NGAP ilişkiyi kapatır.
- `libsctp` (kurulu: 1.0.19), tek bağlantılı soket, `SCTP_NODELAY`, `SCTP_EVENTS`. `epoll` ile CP thread'inde.
- **Yerel adres** zorunludur ve tek adrestir; 0.0.0.0 reddedilir. Yerel adrese bağlanmayan soketin INIT'i, makinenin ağ kartınınki dahil bütün adreslerini karşı uca sunar. Yapılandırma anahtarları `ngap.local_address` ve `ngap.amf_address`'tir (`platform.md` 4.7); ikisi de zorunludur.
- **Mesaj sınırı** 256 KiB'tır (karar); daha uzun mesaj gönderen eşin ilişkisi kapatılır. En uzun geçerli mesaj, 16 RRC bölütlük UE yeteneğini taşır: 16 · 9000 = 144 000 bayt ([331] 6.2.2 `ULDedicatedMessageSegment`, [323] 4.3.1).
- **Bağlantı denemesi**, sessiz eşte 7 s sonra `on_closed()` ile biter: INIT 1 s sonra ve ondan 2 s sonra yinelenir, son yanıt 4 s beklenir (hesap: 1 + 2 + 4). Çekirdeğin varsayılan sınırı dakikalardır ve aşağıdaki aralıkları bozar.
- **Sessiz kopma** (eş kapanış bildirmeden kaybolur): kalp atışı 5 s, RTO başlangıç / en az / en çok 1 / 1 / 5 s, yol ve ilişki için en çok 4 yineleme (karar; soket seçenekleri, sistem ayarı gerekmez). `on_closed()`'a kadar geçen süre, ölçüm (`unshare -Urn` içinde `lo` kapatıldı; varsayılan 1 koşu):

  | Durum | Çekirdek varsayılanı | Bu değerlerle |
  |---|---|---|
  | İlişki boşta | 593 s | 28–33 s |
  | Yolda veri var | 208 s | 9–12 s |

- Kopma: tüm UE'ler RRCRelease ile bırakılır; 1, 2, 4 … 30 s aralıkla yeniden bağlanılır ve NG Setup yinelenir. NG SETUP FAILURE'daki `TimeToWait` beklenir.
- **NG Setup süresi:** gNB, NG SETUP REQUEST'e 10 s içinde yanıt almazsa ilişkiyi kapatır ve 1…30 s aralığıyla yeniden bağlanır (karar). Linux 6.8 SCTP, okunmamış veri birikmişken eş yeniden başlarsa bunu bildirmeyebilir.
- **Eşin yeniden başlaması:** eş, ilişki açıkken yeniden INIT gönderebilir ([412] 7). Aynı uçta gelen ikinci `on_connected()`, kopma ve yeni bağlantı demektir: eski durum silinir. gNB, kopmadaki gibi UE'leri bırakır ve NG Setup'ı yineler; AMF'nin yaptığı `core-network.md` 7.2'dedir.
- **Gönderilemeyen mesaj:** ilişki açıkken `send()` `false` dönerse NGAP ilişkiyi kapatır (karar). Atılan mesaj iki ucun durumunu ayırır; yeniden kurulan ilişki ve NG Setup eşitler. UE'ye ait bir mesaj kodlanamazsa yalnız o UE bırakılır: AMF'ye o bağlantı için kısmi NG RESET, RRC'ye `ContextReleaseCommand` gider (7.2).

### 7.2 Yordamlar

| Yordam | [413] | Yön | İlk sürüm |
|---|---|---|---|
| NG Setup | 8.7.1 | gNB→AMF | Var |
| AMF Configuration Update | 8.7.3 | AMF→gNB | Var |
| RAN Configuration Update | 8.7.2 | — | Yok: yapılandırma süreç boyunca sabittir (`platform.md` 4.7); değişiklik yeniden başlatma ve NG Setup ister |
| NG Reset | 8.7.4 | ↔ | Var; AMF→gNB tümü ve kısmi, gNB→AMF yalnız kısmi |
| Error Indication | 8.7.5 | ↔ | Var |
| AMF Status Indication | 8.7.6 | AMF→gNB | Var |
| Overload Start / Stop | 8.7.7, 8.7.8 | AMF→gNB | Var; UE kabulünü sınırlar |
| Initial UE Message | 8.6.1 | gNB→AMF | Var |
| DL / UL NAS Transport | 8.6.2, 8.6.3 | ↔ | Var |
| NAS Non Delivery Indication | 8.6.4 | gNB→AMF | Var |
| Initial Context Setup | 8.3.1 | AMF→gNB | Var |
| UE Context Release Request / Release | 8.3.2, 8.3.3 | ↔ | Var |
| UE Context Modification | 8.3.4 | AMF→gNB | Var; anahtar değişimi 6.8.6 |
| PDU Session Resource Setup / Release / Modify | 8.2.1, 8.2.2, 8.2.3 | AMF→gNB | Var; akış ekleme/silme 6.8.3 |
| PDU Session Resource Notify | 8.2.4 | gNB→AMF | Var; GBR bildirimi 2.4.1 |
| Paging | 8.5.1 | AMF→gNB | Var |
| UE Radio Capability Info Indication | 8.14.1 | gNB→AMF | Var |
| UE Radio Capability Check | 8.14.2 | AMF→gNB | Var (6.8.4) |
| Handover, Path Switch, uyarı mesajları, konum | 8.4, 8.9, 8.12 | — | Yok; Error Indication. Location Reporting Control'ün yordam kritikliği `ignore`'dur ([413] 9.4.3): yanıtsız yok sayılır |

NG SETUP REQUEST içeriği: Global RAN Node ID, RAN Node Name, Supported TA List (TAC, PLMN, S-NSSAI), Default Paging DRX ([413] 9.2.6.1).

INITIAL UE MESSAGE her zaman `UE Context Request` taşır (karar): AMF bununla Initial Context Setup başlatmak zorundadır ([413] 8.6.1.2) ve 6.3'teki sıra buna dayanır. `AMF Set ID` yazılmaz: yalnızca yeniden yönlendirilmiş mesajı gösterir ([413] 8.6.1.2).

UPLINK NAS TRANSPORT'ta AMF UE NGAP ID zorunludur ([413] 9.2.5.3). AMF'nin ilk mesajından önce gelen UL NAS, UE başına en çok 8 mesaj bekletilir (karar); fazlası atılır ve günlüğe yazılır. Kimlik öğrenilince, o ilk mesaj işlenmeden önce sırayla gönderilir.

**UE CONTEXT RELEASE REQUEST'in yanıtı** 10 s beklenir (karar; [413] 8.3.2 süre tanımlamaz). UE CONTEXT RELEASE COMMAND gelmezse gNB, AMF'ye o bağlantı için kısmi NG RESET, RRC'ye `ContextReleaseCommand` verir; ikisinin nedeni `release-due-to-ngran-generated-reason`'dır.

gNB, NG RESET'i yalnız kısmi ve tek UE için gönderir: RRC, AMF komutu olmadan `context_released()` çağırınca; AMF UE NGAP ID bilinmeden `request_release()` gelince (istekte bu kimlik zorunludur, [413] 9.2.2.4); yukarıdaki 10 s dolunca; UE'nin bir mesajı kodlanamayınca (7.1). Bilinen kimlikler yazılır ([413] 8.7.4.2.2). Bütün arayüzün durumu yalnız ilişkiyle birlikte yitirilir; onu NG Setup siler ([413] 8.7.1.1).

**Yanıt sırası:** NGAP'ta işlem kimliği yoktur. RRC, bir UE'nin aynı yordamdaki isteklerini geliş sırasıyla yanıtlar; NGAP'ın RRC'siz verdiği yanıt da önceki istekler yanıtlanınca gider (`core-network.md` 8.2).

**AMF'den kimlik hatası** ([413] 10.6): `unknown-local-UE-NGAP-ID`'de yalnız o AMF UE NGAP ID'li, `inconsistent-remote-UE-NGAP-ID`'de yalnız o RAN UE NGAP ID'li bağlantı bırakılır.

PDU SESSION RESOURCE SETUP REQUEST TRANSFER: UL NG-U UP TNL Information, PDU Session Type, QoS Flow Setup Request List zorunlu; Security Indication isteğe bağlı. Session-AMBR, listede en az bir non-GBR akış varsa bulunmak zorundadır; yoksa oturum başarısızdır ([413] 8.2.1.4). Yalnızca GBR akış varken gelirse yok sayılır ([413] 9.3.4.1). Desteklenen tipler: IPv4, IPv6, IPv4v6 (gNB için saydam). Ethernet ve Unstructured reddedilir.

Kritiklik, anlaşılmayan veya eksik IE'de ([413] 10.3.4.2, 10.3.5):

| Kritiklik | İşlem | Bildirim |
|---|---|---|
| reject | İşlevsel istek hiç uygulanmaz | Yordamın başarısızlık mesajı; yoksa Error Indication. `Criticality Diagnostics` ile |
| ignore and notify | IE yok sayılır, kalan içerikle yordam sürer | Yordamın yanıt mesajında `Criticality Diagnostics`; yanıtı yoksa Error Indication |
| ignore | IE yok sayılır, yordam sürer | Yok; günlüğe yazılır |

**Oturum transferindeki hata.** Setup ve Modify isteklerindeki transferin IE'lerine aynı üç değer uygulanır, ama `reject` yalnızca o oturumu düşürür: neden ve `Criticality Diagnostics` oturumun Unsuccessful Transfer'ında gider ([413] 9.3.4.16, 9.3.4.17). `ignore and notify` mesajın yanıtında bildirilir. PDU Session Resource Release'in yanıtında oturum başına başarısızlık yoktur; oradaki `reject` mesajın tamamını reddeder. Çözülemeyen transfer mesajın tamamını düşürür ([413] 10.2).

**IE sırası** bozuk mesaj reddedilir ([413] 10.3.6); gevşek kip yoktur (karar). Open5GS 2.8.0 bir mesajda sıraya uymaz (`src/amf/ngap-build.c`): UE CONTEXT MODIFICATION REQUEST'i UE CONTEXT MODIFICATION FAILURE ile reddedilir.

Yordamın kendisi anlaşılmazsa (`decode_aper` `unsupported` döner; 8.3) aynı üç değer zarfın kritikliğine uygulanır ([413] 10.3.4.1): `reject` → yordam Error Indication ile reddedilir; `ignore and notify` → yok sayılır, Error Indication gönderilir; `ignore` → yok sayılır. Error Indication'ın `Criticality Diagnostics`'i Procedure Code, Triggering Message ve Procedure Criticality içerir; üçü de `read_ngap_envelope()`'tan gelir. `parse_error`'da neden, aktarım sözdizimi hatasıdır ([413] 10.2).

### 7.3 GTP-U

- UDP 2152 ([281] 4.4.2). UL ve DL aynı soket; alma `recvmmsg`, gönderme `sendmmsg`. Alma tamponu 1,25 MB istenir (1 Gb/s · 10 ms / 8); verilen azsa açılışta `warn` (`net.core.rmem_max`, `platform.md` 2.8).
- N3 dış IP başlığında DSCP 0 kalır (karar): gNB ile UPF aynı makinededir, `lo`'da kuyruk yoktur (`qdisc noqueue`). Standart işaretlemeyi ister ([281] 4.4.1, [414] 5.4); UPF ayrı makineye taşınır ve yolda DiffServ kullanılırsa akış başına DSCP eklenir.
- **Yerel adres:** `n3.address`, varsayılan 127.0.0.2; UPF 127.0.0.1'dedir ve iki uç da 2152'yi dinler (`core-network.md` 6.4). 0.0.0.0 yapılandırma denetiminde reddedilir; soket `SO_REUSEADDR`/`SO_REUSEPORT` ile açılmaz. DL TNL bilgisinde AMF'ye bu adres bildirilir. Ayrı makinedeki UPF için arayüz adresi yazılır.
- Başlık 8 bayt; E, S veya PN varsa + 4 bayt ([281] 5.1). G-PDU'da sıra numarası gönderilmez, alınan okunmaz. Echo Request/Response, Error Indication ve Supported Extension Headers Notification'da S = 1 zorunludur ([281] 5.1).
- N3 G-PDU, PDU Session Container uzantısını (tip 0x85) taşır ([281] 5.2.2.7). DL tip 0: QFI, PPP, RQI okunur. UL tip 1: QFI yazılır ([415] 5.5.2).
- TEID: oturum başına bir DL tüneli vardır, DRB başına değil ([413] 9.3.4.2). 32 bit; üst 12 bit nesil sayacı, alt 20 bit (UE, PDU oturumu) dizini. DRB, tünel içinde QFI ile seçilir (Bölüm 5). Yeniden kullanılan dizinde eski paket yanlış UE'ye gitmez (karar). `ran-cp` üretir: nesil(12) << 20 | UE dizini << 8 | PDU oturum kimliği. Nesil (UE dizini, oturum) başınadır, açılışta rastgele başlar, her AddSession'da artar, 0 atlanır; ModifySession TEID'yi değiştirmez.

| Mesaj | İşlem | Kaynak |
|---|---|---|
| Echo Request | Echo Response (Recovery) | [281] 7.2.1, 7.2.2 |
| G-PDU, bilinmeyen TEID | Atılır; Error Indication. TEID 0 ise yanıt gönderilmez | [281] 7.3.1 |
| G-PDU, bilinen TEID, DL PDU Session Container'ı yok | Atılır, sayılır, yanıtlanmaz: Container N3'te zorunludur, QFI'siz DRB seçilemez. T-PDU'suz G-PDU da sayılıp atılır | [281] 5.2.2.7 |
| Length alanı datagramın boyuna uymayan paket | Atılır, sayılır; yanıt yok | [281] 9.1, TS 29.060 V17.4.0 11.1.2 (https://www.etsi.org/deliver/etsi_ts/129000_129099/129060/17.04.00_60/ts_129060v170400p.pdf) |
| Error Indication alma | Oturum bırakılır; CP'ye olay | [281] 7.3.1 |
| End Marker | Path Switch yok; sayılır, atılır | [281] 7.3.2 |
| Supported Extension Headers Notification | Bilinmeyen zorunlu uzantıda gönderilir; gelen sayılır. İkisi de günlüğe, saniyede en çok birer satır | [281] 7.2.3 |

**Yol denetimi:** yol = (yerel adres, UPF adresi). Etkin oturumu olan yola 60 s'de bir Echo Request gönderilir; aynı yola 60 s'den sık yeni istek gönderilmez ([281] 7.2.1). Yanıt gelmezse aynı sıra numarasıyla yinelenir: T3-RESPONSE = 3 s (karar), N3-REQUESTS = 5 ([281] 11, 12.3). 15 s sonunda (hesap: 5·3) yol hatalıdır; UP `N3PathFailure` bildirir, CP o yoldaki oturumları bırakır. Kurulmakta olan oturumun Error Indication'ı ve yol hatası saklanır; yordam bitince oturum bırakılır. Üç değer `n3.echo_interval_s` (≥ 60), `n3.t3_response_ms`, `n3.n3_requests` anahtarlarıdır ([281] 12.1: sabitlenemez); `src/gnb` bunları `N3Options`'a yazar.

---

## 8. ASN.1

### 8.1 Derleyici seçimi

| Aday | UPER | APER | Çıktı | Lisans | Son sürüm / etkinlik (2026-12-23) | Sonuç |
|---|---|---|---|---|---|---|
| [ASN1C-M] mouse07410/asn1c | Var | Var | C | BSD-2-Clause | v1.5.3, 2026-10-07; commit `2483a016`, 2026-12-17 | **Seçildi** (commit) |
| [ASN1C-V] vlm/asn1c | Var | Yok (README) | C | BSD-2-Clause | v0.9.29, 2026-06-22 | APER yok |
| [ASN1SCC] ESA asn1scc | Var | Yok | C, Ada | GPL + istisna | 4.9.243.0, 2026-12-20 | APER yok |
| [ASN1TOOLS] asn1tools | Var, kısıtlı | C üretiminde yok | C (OER/UPER) | MIT | — | NGAP üretemez |
| [PYCRATE] pycrate | Var | Var | Python | LGPL-2.1 | — | Yalnızca testte ikinci codec |

RRC, UPER; NGAP, APER ister. Tek araçla ikisini üreten ve C++'tan bağlanabilen tek aday [ASN1C-M]'dir.

RRC/NGAP derleyebildiğine dair kanıt:
- OAI, RRC 17.3.0'ı bu çatallanmanın sabitlenmiş bir sürümüyle `-gen-UPER -gen-APER` ile üretir ([OAI-CM], [OAI-RRC]). [OAI-BH], daha yeni bir sürümün F1/NG'yi bozduğunu not eder; bu yüzden sürüm sabitlenir.
- Open5GS, NGAP kodunu aynı çatallanmanın `vlm_master` dalından üretir ([O5GS-A]).
- Yerel sınama (Bölüm 14): 38.331 V17.18.0 ve 38.413 V17.15.0 hatasız üretildi ve derlendi; 28 mesaj pycrate çıktısıyla bayt düzeyinde aynı.

**Karar:** mouse07410/asn1c, commit **`2483a0168f2c6854f7cd59f39fd18fd9f19a8487`** (2026-12-17). Son sürüm v1.5.3 kullanılmaz: UTF8String'in SIZE kısıtını PER'de görünür sayar ve uzunluğu yanlış kodlar ([ASN1C-636]). X.691'de UTF8String bilinen çarpanlı tip değildir, uzunluğu kısıtsız kodlanır.

| 26 mesaj (14 + 8 + `Extended-RANNodeName` ×2, `Extended-AMFName` ×2) | v1.5.3 | `2483a016` |
|---|---|---|
| pycrate ile bayt eşitliği | 24/26: UTF8String'li `Extended-RANNodeName` ve `Extended-AMFName` hatalı | 26/26 |

`-flegacy-per-string-size` bayrağı kullanılmaz: eski, hatalı biçimi geri getirir. Aynı commit, bilinmeyen birden çok SEQUENCE uzantısını APER'de atlayan düzeltmeyi de içerir (depodaki PR 639); yeni sürüm AMF'lerin eklediği alanlar için gereklidir. Yükseltme, 13.2'deki karşılaştırma testleri geçmeden yapılmaz.

Hız (sarmalayıcıyla, ölçüm; Bölüm 14): 40 MHz SIB1 çözme + denetim + bırakma 10,8 µs, denetim + kodlama 7,3 µs; 201 bant birleşimli, 5096 baytlık UE-NR-Capability 0,49 ms ve 0,26 ms. Değerler, bırakılan belleğin silinmesinden (8.2) öncedir; silmeyle çözme aynı koşulda SIB1'de 12,0 → 13,6 µs, 5096 baytlık yetenekte 580 → 743 µs. Kontrol düzlemi için yeterlidir. Çözme bellek ayırdığı için slot yolunda kullanılmaz.

### 8.2 Kaynak ve üretim

ASN.1 metni 3GPP belgesindeki `-- ASN1START` / `-- ASN1STOP` arasından çıkarılır. NGAP metninde tipografik tırnaklar ASCII'ye çevrilir. RRC'den yalnızca `NR-RRC-Definitions` modülü alınır.

| Dosya | SHA-256 |
|---|---|
| 38331-hi0.zip | `8c1230870f8afea21227bc3c5db8965b67c1d3044446718ee9250f15221fbcdb` |
| 38413-hf0.zip | `6aef2bff270c5e8d9283a3ca5da5c4cba21151cdbf382f52fb30e5d1c892d5e6` |

- `/scripts/fetch_asn1.py`: asn1c kaynağını ve iki belgeyi indirir (3 deneme), SHA-256 doğrular, modülleri çıkarır. İndirilenler `build/cache/asn1`'de saklanır (`GSTACK_ASN1_CACHE`); dolu önbellekle derleme ağ istemez.
- `CMake`: asn1c'yi `src/common/asn1/asn1c.patch` ile yamalayıp `ExternalProject` ile derler; `src/common/asn1/generate.py` kodu derleme dizinine üretir.
- ASN.1 metni ve üretilen kod depoya konmaz (15, K1).

Ortak bayraklar:

```
--strict-mode -fcompound-names -findirect-choice -fno-include-deps -gen-UPER -gen-APER
-no-gen-BER -no-gen-CBOR -no-gen-OER -no-gen-JER -no-gen-XER
-no-gen-random-fill -no-gen-example
```

| Modül | Ek bayrak |
|---|---|
| RRC | `-fprefix=rrc_ -fgen-only-pdu-deps` ve `-pdu=`: BCCH-BCH-Message, BCCH-DL-SCH-Message, PCCH-Message, DL-CCCH-Message, DL-DCCH-Message, UL-CCCH-Message, UL-DCCH-Message, CellGroupConfig, UE-NR-Capability, UE-CapabilityRequestFilterNR |
| NGAP | `-fprefix=ngap_ -pdu=all` |

- Önek zorunludur: iki modülde aynı adlı tipler vardır (S-NSSAI, Paging…). İki üretimin çalışma zamanı dosyaları aynıdır; bir kez derlenir.
- `--strict-mode` yalnızca üretece verilir: ENUMERATED denetimi sonraki sürümün değerini tanır, dizgiler harf kümesiyle denetlenir. Çalışma zamanı bu kipte derlenmez: son alandan sonraki bitlerin 0 olmasını ister, oysa sonraki sürümün uzantısı oradadır ([331] A.3.3).
- Üretilen dosya adlarını asn1c belirler; derleme onları önceden bilemez. `generate.py` 3000'den fazla `.c` dosyasını adı belli 28 birimde toplar (RRC 16, NGAP 8, çalışma zamanı 4).

`asn1c.patch`'in değişiklikleri; her birinin yokluğunu bir test yakalar:

| Konu | Yamasız davranış |
|---|---|
| Sonraki sürümün değerleri: kök dışı INTEGER ve SIZE, bilinmeyen ENUMERATED ve CHOICE | Kök dışı değer bütün mesajı düşürür; alıcı hiçbirinden haberdar olmaz |
| `OCTET STRING (CONTAINING …)` sonundaki uzantı | Mesaj düşer |
| UPER, öğesi yapı olan ve 200'den uzun SEQUENCE OF | Çözülmez: 201 bant birleşimli UE-NR-Capability |
| APER, INTEGER (0..2⁶⁴ − 1) | Çözülmez: `usageCountUL`, `usageCountDL` |
| UTF8String: vekil kodlar, U+10FFFF üstü, 5 baytlık diziler | Kabul edilir |
| C++'ta `SIZE_MAX` | Yarı değerine yeniden tanımlanır |
| Açık tip tamponu ve BIT STRING | İçeriği silinmeden serbest bırakılır (K_gNB); silme yalnız `ASN_CLEAR_FREED_MEMORY` ile derlenen üretilmiş koddadır |

### 8.3 Sarmalayıcı

`/src/common/asn1`:
- `asn1::Ptr<T>`: `ASN_STRUCT_FREE` çağıran sahip işaretçi. Mesaj `make`, `emplace` (isteğe bağlı alan), `choose` (CHOICE seçeneği) ve `append` (SEQUENCE OF) ile kurulur; her değer oluştuğu anda mesajındır. `choose`, `present`'ı değerden önce yazar: `present` olmadan seçenek bırakılamaz.
- `Result<Ptr<T>> decode_uper/decode_aper(span, UnknownValues&)` veya `(span, kRejectUnknown)`; `Result<size_t> encode_…(const T&, span)`; `check_uper/check_aper(const T&)`.
- Kısıt denetimi zorunludur: çözmeden sonra yamanın eklediği `asn_check_received_constraints`, kodlamadan önce `asn_check_constraints_with_syntax` ile. Sözdizimi RRC'de `ATS_UNALIGNED_CANONICAL_PER`, NGAP'te `ATS_ALIGNED_CANONICAL_PER`'dir. Sözdizimi almayan `asn_check_constraints`, `OCTET STRING (CONTAINING …)` içeriğini yanlış kuralla çözer ve geçerli 26 mesajın 5'ini reddeder (ölçüm). Hata ayrıntısı yalnızca günlüğe gider.
- **Bu sürümün tanımlamadığı değer** alımda sözdizimi hatası değildir; adresiyle `UnknownValues` listesine yazılır: bilinmeyen ENUMERATED ve CHOICE, genişletilebilir kısıtın kökü dışındaki INTEGER ve SIZE. Çağıran her çözmede seçer, varsayılan yoktur: listeyi verir ya da `kRejectUnknown` ile böyle bir mesajı `parse_error` olarak reddeder. NGAP codec'i (`src/ran/ngap/codec/`) listeyi hep ister ve kök dışı kalabilen her değerin aralığını ve uzunluğunu kullanmadan önce kendisi denetler: `kRejectUnknown` geçerli bir mesajı aktarım sözdizimi hatası gibi gösterirdi (7.2). Alıcı alanı `is_unknown()` ile sorar; NGAP'te kullanılamayan değer, IE'sinin kritikliğiyle işlenir (7.2). Kullanılabilirlik (karar): nicelik (bit hızı, süre) ve metin (AMF adı) alanına sığıyorsa kullanılır, kod ve kimlik (5QI, öncelik, QFI, ENUMERATED) kullanılamaz. Bilinmeyen neden `unspecified` olur, UE güvenlik yeteneklerinin ilk 16 biti okunur; gNB'nin kullanmadığı alana bakılmaz. `CONTAINING` içindekiler, içerik ayrıca çözülürken bildirilir. Gönderimde kök dışı değer hatadır. Bilinmeyen IE saklanır (`present` = `…_asn1cUnknown`); listeye yazılmaz, `kRejectUnknown` da onu reddetmez.
- **Mesajdan sonraki baytlar:** UPER'de yok sayılır (dolgu, [331] 8.5; sonraki sürümün uzantısı, [331] A.3.3). APER'de hatadır.
- **Hata kodları:** `parse_error`: bozuk veya kısıta uymayan mesaj. `unsupported`: NGAP zarfı sağlam, yordam veya o yordamın bu mesaj tipi tanımsız; zarfı `read_ngap_envelope()` okur (`ngap_envelope.h`): Procedure Code, Triggering Message, Procedure Criticality ([413] 10.3.4.1). `no_resource`: çıkış tamponu küçük. `invalid_argument`: gönderilecek mesaj tanımına uymuyor.
- C tipleri `rrc/` ve `ngap/` modüllerinin `codec/` alt dizini dışına çıkmaz. Oradan sonra gStack'in kendi C++ yapıları kullanılır; derleyici değişirse yalnızca `codec/` değişir.
- Slot yolu yalnızca önceden kodlanmış bayt dizisi alır (tek MIB, SIB1, SI). Paging mesajı CP thread'inde kodlanır.

---

## 9. Bellek ve veri yolu

### 9.1 Tampon havuzları

Açılışta ayrılır; çalışma anında `malloc` yoktur. Bir havuzdan yalnızca sahip thread blok alır (`phy.md` 6.1, `platform.md` 4.1); bu yüzden paket havuzu thread başınadır.

| Havuz | Sahip | Blok | Adet | Toplam | Kullanım |
|---|---|---|---|---|---|
| `pkt_up` | `ran-up` | 2304 B (128 B baş boşluk, kalan veri + MAC-I) | 16384 | 37,7 MB | N3'ten gelen SDU ≤ 2160 B; UL sıralama kopyası |
| `pkt_up_large` | `ran-up` | 9344 B | 512 | 4,8 MB | 9000 B'ye kadar SDU |
| `pkt_slot` | `ran-slot` | 2304 B | 6672 | 15,4 MB | UL bölüt birleştirme: 4096; tamamlanıp bırakılmamış SDU'lar: 2576 (3.5) |
| `pkt_slot_large` | `ran-slot` | 9344 B | 472 | 4,4 MB | Büyük UL SDU birleştirme: 128; tamamlanıp bırakılmamış SDU'lar: 344 (3.5) |
| `pkt_cp` | `ran-cp` | 2304 B | 1024 | 2,4 MB | SRB SDU, paging, SI; sırasını bekleyen UL SRB mesajının kopyası |
| `pkt_cp_large` | `ran-cp` | 9344 B | 128 | 1,2 MB | Büyük RRC mesajı; sırasını bekleyen büyük UL SRB mesajının kopyası |
| `tb_dl` | `ran-slot` | 16384 B | max_ue · 16 + 32 = 544 | 8,9 MB | DL HARQ TB: 512; ortak dolgu bloğu ve HARQ dışı PDSCH'ler: 32 (hesap: dolgu 1 + HARQ dışı PDSCH 8 · 3 slot = 25 ≤ 32) |
| `tb_ul` | `l1-ul` | 16384 B | 800 | 13,1 MB | L1'in çözdüğü UL TB; L1 en çok 544 (`phy.md` 6.1), L2 en çok 256 tutar (9.3) |

`tb_dl` ve `tb_ul`'nin belleği `src/gnb`'nin ayırdığı ayrı `MappedRegion`'lardandır (`platform.md` 4.1, `phy.md` 6.5); L1 aynı bölgeleri aygıtına tanıtır.

**`pkt_up`'ın paylaşımı (karar):** gönderilen SDU'lar en çok 14 336, UL sıralama kopyaları en çok 1024 blok tutar. Kalan 1024 blok (hesap: 16 384 − 14 336 − 1024), N3 ucunun okuma ve yazma grupları (32 + 32), N3'e giden paketler ve PDCP Control PDU'ları içindir. `pkt_up_large`'da gönderilen SDU'lar en çok 384 bloktur. N3 ucu, paketin sahibini bilmeden önce blok alır; havuz biterse bütün UE'lerin paketi atılır. Bunu 4.2'deki pay kuralı önler.

**`pkt_cp` ve `pkt_cp_large`'ın paylaşımı (karar):** bekleyen UL SRB mesajları en çok 384 ve 96 blok tutar (9.3). Kalan 640 blok (hesap: 1024 − 384), UE başına onaylanmamış en çok 16 DL mesajı (32 · 16 = 512) ile paging, SI ve CCCH'nindir (128); kalan 32 büyük blok, UE başına bir büyük DL mesajı içindir (hesap: 128 − 96). UE'ye aynı anda onaylanmamış tek büyük NAS gider; büyük bir RRCReconfiguration buna eklenebilir (UE başına en çok 2 blok).

Toplamlar hesap: blok · adet. En büyük TB: UL 40 MHz 256QAM 112648 bit = 14081 B, TB CRC ile 14084 B < 16384 (`phy.md` 1.5, 6.1).

**Sahiplik: `phy.md` 6.1'deki tek model, başvuru sayacı.**
- Thread içinde `BufferPtr`; halkada `BufferRef {block, offset, len}` = tam bir başvuru hakkı. Gönderen `share()` veya `release()` ile üretir, alan `adopt()` ile üstlenir. Halkadan alınan her `BufferRef`, mesaj geçersiz olsa da üstlenilir.
- DL TB: MAC `tb_dl` bloğunu yazar, HARQ süreci bir hak tutar; `TxDataRequest` için `share()`. Yeniden iletimde yine `share()`; blok kopyalanmaz ve yayımlandıktan sonra değiştirilmez. ACK, iletim sınırı veya UE silmede HARQ hakkını bırakır; L1 hâlâ okuyorsa bloğu son bırakan L1'dir.
- UL TB: L1, `RxDataEntry` ile hakkını L2'ye geçirir. Sonra her MAC SDU'nun bölgesini yalnızca o SDU'nun alıcısı yazar; bölgeler ayrık olduğundan yerinde şifre çözme yarışsızdır (9.3).
- L1'in tuttuğu `tb_ul` bloklarını MAC, `HarqRelease` ile bıraktırır (2.3).
- `tb_dl` boşsa DCI'sı yazılmış yeni TB'ye ortak dolgu bloğu gider (`no_block`); RLC verisi ve TA komutu sonraki TB'ye kalır.
- Öteki havuzlar boşsa: DL paketi N3 girişinde atılır (sayaç); UL'de L1 TB'yi çözmez, LLR'leri saklar, `tb_ok = false` ve `PoolExhausted` bildirir; RV sırası sürer (2.3).

### 9.2 DL yolu

```
N3 recvmmsg ──► pkt_up bloku (tek çekirdek kopyası)
  GTP-U başlığı işaretçiyle atlanır; QFI okunur
  SDAP: DRB seç
  PDCP: SN ata, başlığı baş boşluğa yaz; NIA(başlık + veri) → MAC-I'yi sona yaz
        → NEA(veri + MAC-I) yerinde; PDCP ve SDAP başlığı açık kalır
  ──SPSC──► RLC tx_queue (işaretçi)
  MAC pull: başlıklar + yük ──► tb_dl (tek toplama kopyası)
  ──► TxDataRequest(BufferRef)
```

Toplama kopyası gereklidir: L1 bitişik TB ister ve HARQ aynı baytları yeniden iletir. Süresi 13062 B soğuk veri için 2,9 µs (ölçüm), 500 µs slotun %0,6'sı.

### 9.3 UL yolu

```
L1 ──► tb_ul (BufferRef)
  MAC: SDU görünümleri (kopyasız, tb_ul başvurusu artar)
  RLC: tam SDU → görünüm; bölütlü SDU → pkt_slot bloğuna birleştirme kopyası
  ──SPSC──► PDCP: veri + MAC-I'yi yerinde çöz (bölgeler SDU'lar arasında örtüşmez),
            MAC-I'yi doğrula ve kes, sırala
  SDAP: başlığı atla, QFI
  GTP-U: iovec [16 B başlık][yük] ──► sendmmsg
```

`tb_ul` bloğu son SDU gönderilince serbest kalır. L1 en çok 544 blok tutar (`phy.md` 6.1); RLC, PDCP ve N3 kuyruğuna 256 blok kalır (hesap: 800 − 544). Sıralamada bekleyen SDU'ların tuttuğu blok sayısı 128'i aşarsa kalanlar `pkt_up`'a kopyalanır; böylece L1 sınırdayken bile en az 128 blok akışa kalır (hesap: 256 − 128). Kopya da alınamazsa, yalnızca teslim sırasını bekleyen SDU'lar için sınır 192'dir; o zaman en az 64 blok kalır (hesap: 256 − 192).

**N3 kuyruğu (karar):** PDCP'nin bıraktığı SDU, N3'e gidene kadar bloğunu tutar. Kuyruğun sınırı 80 `tb_ul`, 512 küçük (`pkt_slot`, `pkt_up`) ve 32 büyük bloktur; her UE bunların üstünde toplam bir blok daha tutabilir. Kesin üst sınır bu yüzden 112 `tb_ul`, 544 küçük ve 64 büyük bloktur (hesap: sınır + max_ue 32). PDCP'nin 128'i ve halkadaki 2 UL slotunun 16 TB'siyle `tb_ul`'de 256'dır (hesap: 128 + 112 + 2 · 8). DRB'nin kuyruğundaki son paketle aynı bloktaki paket yeni blok saymaz. Yeni blok getiren paket, UE'nin tuttuğu blok sayısı boş yer sayısından az değilse atılır ve sayılır: tek UE en çok 40, birlikte dolan n UE'nin her biri 80 / (n + 1) `tb_ul` bloğu tutar. Sınır üstü blok, kuyruğu boş olan DRB'nin paketi içindir: UE'nin böyle bir bloğu bekliyorsa paket atılır, beklemiyorsa alınır; UE'nin ya da başkalarının seli sesini böyle kesmez. N3'e ms başına en çok 112 paket gider, birikmiş hak en çok 1024 pakettir. Tepe hız 40 baytlık IP paketleriyle ms başına 111 pakettir (hesap: 43,4 Mb/s / 8 / 49 B). Tepe hızda ve o hızda tek UE'nin 80 ms süren boşluğunun kapanmasında atılan paket 0'dır (ölçüm).

Sırası gelmeyen SRB mesajı, şifreli haliyle `pkt_cp`'ye, 2304 bayttan uzunsa `pkt_cp_large`'a kopyalanır; özgün blok hiçbir durumda bekletilmez. `t-Reordering` sonsuz olduğundan bekletilseydi, boşluk bırakan üç UE `tb_ul` ve `pkt_slot_large` bloklarını süresiz tutabilirdi. SRB başına en çok 64 küçük ve 16 büyük mesaj bekler (`UECapabilityInformation` en çok 16 parçadır, [331] 6.2.2 `segmentNumber` 0…15). Her SRB'nin 4 küçük, 1 büyük yeri kendisinindir; kalan 128 ve 32 yer ortaktır (hesap: 384 − 64 · 4, 96 − 64 · 1), bir UE bunların en çok yarısını alır. Sınır aşılınca olan 4.3'tedir.

### 9.4 Yeniden iletim verisi

RLC AM, SDU'yu ACK'e kadar tutar. PDCP, yeniden kurma için aynı bloğa ikinci bir hak tutar; ek kopya yoktur. RLC teslim bildirimiyle iki hak da bırakılır. SLOT bloğu yalnızca okur.

### 9.5 Yeniden kurma el sıkışması

İki sorun vardır:
- UP, AM DRB'nin onaylanmamış SDU'larını yerinde yeniden şifreler (4.5); aynı blokları SLOT'taki RLC `pull_pdu` ile okuyor olabilir.
- Anahtar yenilemede UE, RRCReconfiguration'ı işleyene kadar eski C-RNTI, eski SN ve eski anahtarla gönderir. Bu PDU'lar yeni RLC/PDCP varlığına girmemelidir ([331] 5.3.5.5.2, [323] 5.1.2).

Çözüm: SLOT tüm taşıyıcıları tek anda eski varlıktan yeniye geçirir ve bunu halkadaki sıralı bir **engel** mesajıyla duyurur; UP ve CP engelden önce yeni anahtara geçmez. Kilit, bekleme ve kopya yoktur.

**Epoch:**
- Sayaç UE başınadır (`uint16_t`, sahibi CP). Yeniden kurma, anahtar yenileme, DRB ekleme ve DRB silme onu bir artırır.
- Taşıyıcının `epoch`'u, onu etkileyen son olayın değeridir. Yeniden kurma ve yenileme kullanılmayanlar dahil tüm LCID'leri, ekleme ve silme tek LCID'yi etkiler.
- Komut tek `epoch` ve `lcid_mask` taşır; veri, teslim ve engel mesajları `BearerId.epoch` taşır.

**Kabul kuralı.** Taşıyıcı kaydında iki şey tutulur:
- *Etkin epoch:* SLOT'ta ve CP'de taşıyıcı başına bir tane; UP'ta DRB'nin göndericisi ve alıcısı için ayrı ayrı. **Etkin anahtar da yön başınadır.** DRB başına tek anahtar yetmez: art arda iki yeniden kurmada gönderici ikinci engeli, alıcı daha birinciyi okumuş olabilir; o zaman iki yön farklı anahtar kullanır.
- *Bekleyen komutlar* (UP ve CP): okunmuş, engeli henüz gelmemiş `ReestablishDrb`'lerin (CP'de kendi yenilemesinin) `epoch`'u ve anahtarı. SLOT'ta yoktur; SLOT engeli bekleyen değil, yazandır.

| Mesaj | Karşılaştırılan |
|---|---|
| Veri: `dl_sdu`, `dl_srb`, `ul_sdu`, `ul_srb`; `RlcStatus::Delivered`, `TxFill` | O yönün **etkin** `epoch`'u |
| Engel: `ul_sdu` ve `ul_srb`'de `barrier = true`; `RlcStatus::Barrier` | **Bekleyen komutların** `epoch`'ları |

1. Eşitse işlenir.
2. Eşit değilse alıcı kendi komut halkasını (`l2_cmd` veya `up_cmd`) sonuna kadar boşaltır ve yeniden karşılaştırır. Bu sırada okunan her komut **hemen uygulanır**, slot başına ertelenmez.
3. Hâlâ eşit değilse mesaj eskidir: yükü okunmaz, yalnızca hakkı bırakılır.

- Bekleyen komutun `epoch`'unu taşıyan veri engelden önce gelemez: SLOT engeli yazmadan o taşıyıcının yeni `epoch`'lu verisini yazmaz.
- SLOT'ta 2. kural slotun 5. adımında (2.1) işler. `QuiesceBearers {on_arrival = false}` orada okunursa geçiş o anda yapılır. Güvenlidir: 3. adımda ayrılan UL PDU'ları eski `epoch`'la yazılmıştır, MAC PDU'su ise 7. adımda kurulur; arada yarım PDU yoktur.
- CP sayacın sahibi olduğundan `ul_srb`'de boşaltacağı komut yoktur: yenilemede engele kadar eski `epoch`'lu mesajı eski anahtarla işler, yeniden kurmada atar.

Daha yeni `epoch`'lu mesaj 3. adıma düşemez ve bekletme listesi gerekmez, çünkü CP komutu önce, o olayın ilk yeni `epoch`'lu mesajını **tüketecek** thread'e yazar:

| Olay | İlk yeni `epoch`'lu mesaj | CP'nin yazma sırası |
|---|---|---|
| Yeniden kurma, yenileme | SLOT'un engeli; tüketen UP | `up_cmd` → `l2_cmd` → `dl_srb` |
| DRB ekleme | UP'ın `dl_sdu`'su; tüketen SLOT | `l2_cmd` → `up_cmd` → `dl_srb` |
| DRB silme (Complete'te) | yok | `up_cmd` → `l2_cmd` |

Zincir: CP birinci komutu, sonra ikinciyi yazar; ikinciyi okuyan thread mesajı yazar; mesajı okuyan thread'e birinci komut görünürdür (her halka release/acquire). SRB'de komut ve SDU aynı thread'den, bu sırayla çıkar.

**Anahtar yenileme (6.8.6):**

| # | Thread | İşlem |
|---|---|---|
| 1 | CP | `epoch`'u artırır. DRB başına `ReestablishDrb {epoch, yeni anahtar}`; `QuiesceBearers {lcid_mask = tümü, epoch, rnti = yeni C-RNTI, on_arrival = true}`; sonra RRCReconfiguration'ı eski anahtar ve eski `epoch` ile SRB1'e verir. `ul_srb` engeline kadar başka SRB SDU'su göndermez |
| 2 | UP | `pump`'ı durdurur; N3'ten gelen SDU'lar SN'siz kuyrukta bekler. UL'yi eski anahtarla almayı sürdürür |
| 3 | SLOT | Komutu saklar, hiçbir şeyi sıfırlamaz: eski C-RNTI'de iki yönde eski varlıklarla çalışır ve kuyruğunu boşaltır. Bu sürede `RadioLinkFailure` üretmez (DTX, `maxRetxThreshold`); UE'nin eski C-RNTI'yi bırakması olağandır, yordamı CP'nin süresi korur. RLC, `maxRetxThreshold`'dan sonra da SDU'yu yinelemeyi sürdürür; dursaydı RRCReconfiguration UE'ye hiç ulaşmaz, kopma da bildirilmediğinden UE 5 s sonra bırakılırdı |
| 4 | SLOT | C-RNTI MAC CE'si yeni C-RNTI'yi taşıyan Msg3 gelince, o MAC PDU'nun SDU'larından önce **SRB1, SRB2 ve tüm DRB'leri birlikte** geçirir: eski RNTI için `HarqRelease`, `IRlcEntity::reestablish(epoch)` (SDU'lar bırakılır, haklar sonraki slotlarda düşer; durum sıfırlanır), son `RlcStatus::Delivered`, ardından engel (`rlc_status` **ve** `ul_sdu`; SRB'de `ul_srb`). Bundan sonra eski C-RNTI'li sonuçlar atılır (2.3, `handle`) |
| 5 | SLOT | Yeni C-RNTI'ye yeni iletim için UL izni verir; çekişme bununla çözülür (2.6). DL, yeni C-RNTI'de ilk `tb_ok` PUSCH gelene kadar kapalıdır; o PUSCH'la bütün taşıyıcıların DL'i açılır (`resume_mask` bu kipte okunmaz) |
| 6 | UP | Alıcı `ul_sdu` engelinde, gönderici `rlc_status` engelinde yeni anahtara geçer; iki halka ayrı olduğundan hangisinin önce geleceği belirsizdir. Komut ancak iki yön de geçince silinir ve `UpEvent::Applied` o zaman yazılır. Gönderici, onaylanmamış SDU'ları COUNT sırasıyla `pump` içinde yeniden şifreler ve yeni `epoch` ile `dl_sdu`'ya yazar; her adımda RLC doluluk hedefi (4.2) kadar iş yapar |
| 7 | CP | Bir SRB'yi, o SRB'nin engelini `ul_srb`'de okuduktan sonra yeni anahtar ve yeni `epoch` ile kullanır. Complete gelince eski anahtar kümesini siler; o anda iki SRB'nin engeli de okunmuştur (aşağıdaki SRB kuralı), RRC ve PDCP bunu ayrıca denetlemez |

Halka doluysa engel taşıyıcı kaydında bekler, sonraki slotta yazılır; atılmaz. Engel yazılmadan o taşıyıcının yeni `epoch`'lu verisi yazılmaz. SRB'lerde kural ikisini birlikte bağlar: UE'nin yazılmayı bekleyen bir SRB engeli varken SLOT, o UE'nin hiçbir SRB'sinden yeni `epoch`'lu SDU'yu `ul_srb`'ye yazmaz; RLC onu onaylamaz, UE yineler. İki engelin kendi arasındaki sırası önemsizdir. `ul_srb` tek yazarlı FIFO olduğundan CP iki engeli de yeni `epoch`'un ilk mesajından, dolayısıyla Complete'ten önce okur. DRB engelleri Complete'i bekletmez.

**Hakların bırakılması:** RLC; onay (UM: gönderme, atma), yeniden kurma ve kapatmada SDU'ları o anda bırakır, tampon hakları sonraki slotların `tick()`'inde bütün AM ve UM varlıkları için birlikte slot başına en çok 256 düşer. Açık varlık yoksa bekler. Geç düşen hak yalnız başvuru sayacına dokunur; yük engelden sonra okunmaz. Bu sürede bir blok hem eski kayıtta hem PDCP'nin yeniden verdiği SDU'da bulunabilir; yeni SDU'ya kayıt kalmamışsa en eski hak o anda düşer. Tampon havuzları `RlcFactory`'den uzun yaşar.

**RRC yeniden kurma (6.5):** aynı adımlar, şu farklarla: UE eski C-RNTI'yi bıraktığından `on_arrival = false`, `rnti` = TC-RNTI; 4. adım komut okunur okunmaz uygulanır (olağan: slot başı; uyuşmazlıkta 5. adım) ve bekleyen `on_arrival` komutunu iptal eder. UE `spCellConfig`'i bıraktığından ([331] 5.3.7.2) SLOT, UE'ye özel PUCCH, SR, CSI, SRS kaynaklarını ve DCI 0_1/1_1'i kapatır, 8 DL HARQ süreci kullanır (2.3); 6.5 adım 7'nin `ReconfigureUe`'si yeniden verir. TC-RNTI'nin çekişme kaydı UE'ye bağlanır: CR CE, RRCReestablishment'ı taşıyan ilk MAC PDU'ya konur. `resume_mask` = SRB1: RRCReestablishment, engel beklenmeden yeni anahtar ve yeni `epoch` ile gider. SRB2 ve DRB'lerin DL'i 6.5 adım 7'nin Complete'iyle, `ResumeBearers {lcid_mask, epoch}` ile açılır. UL alma hiçbir durumda buna bağlı değildir.

**Yinelenen istek:** RRCReestablishment UE'ye ulaşmazsa UE'nin çekişmesi çözülmez; yeni bir TC-RNTI ile, yine eski C-RNTI ve eski K_RRCint ile yeniden ister ([321] 5.1.5, [331] 5.3.7.4).
- CP, eski K_gNB, NCC, K_RRCint ve C-RNTI'yi RRCReestablishmentComplete'e kadar saklar. İstekteki C-RNTI eskiyse taban anahtar yine eski K_gNB'dir; ilk yanıtın TC-RNTI'siyse UE yanıtı almıştır, taban K_gNB*'dır.
- Her istek yeni bir yeniden kurmadır: `epoch` artar, `QuiesceBearers.rnti` yeni TC-RNTI'dir.
- K_gNB* ve SRB1 COUNT'u (0) ilk yanıttakiyle aynıdır. Yanıt bu yüzden aynı `rrc-TransactionIdentifier` ile, bayt bayt aynı üretilir; yoksa aynı anahtar ve COUNT iki farklı mesajda kullanılırdı ([331] 5.3.1.2).

**`t304` dolması:** UE kaynak yapılandırmaya, taşıyıcı durum değişkenleri dahil geri döner ve yeniden kurma ister ([331] 5.3.5.8.3). İstek eski C-RNTI'yi ve eski K_RRCint ile hesaplanmış `shortMAC-I`'yi taşır ([331] 5.3.7.4).
- CP eski K_gNB, NCC, K_RRCint ve C-RNTI'yi Complete gelene kadar saklar; gelmezse T304 + T311 + 1 s = 5 s sonra UE bırakılır (hesap: 1 + 3 + 1).
- İstekteki C-RNTI eskiyse taban anahtar eski K_gNB'dir. Yeniyse UE yenilemeyi bitirmiş, Complete kaybolmuştur: taban anahtar yeni K_gNB'dir.
- Yerel yenilemede yeniden kurmanın K_gNB*'ı, başarısız yenileme anahtarıyla aynıdır: K_gNB, PCI ve ARFCN aynıdır. SRB COUNT'u yine 0'dan başlar. Bu yüzden `t304` durmadan o anahtarla hiçbir şey yayınlanmaz: DL 5. adıma kadar kapalıdır, 7 baytlık Msg3'e SRB1 bölütü sığmaz (2.6).

**DRB ekleme ve silme:**
- Ekleme: `epoch` artar; `ReconfigureUe` (yeni LCID, DL kapalı) → `AddDrb` → RRCReconfiguration; Complete'te `ResumeBearers`.
- Silme: `ReconfigureUe` DRB'nin DL'ini kapatır; Complete gelince `epoch` artar; `RemoveDrb` → `RemoveBearers`. SLOT HARQ'ı boşaltmaz; silinmiş LCID'nin alt PDU'su atlanır (2.7).
- LCID ancak yenileme veya yeniden kurmadan sonra yeniden verilir (6.8.6).

**Neden yarış yok:**
- SLOT'un eski `epoch`'taki tüm okumaları engelin yazılmasından (release) önce, UP'ın tüm yazmaları engelin okunmasından (acquire) sonradır. SPSC halka bu iki noktayı `happens-before` ile bağlar.
- Engelden sonra blokta başka okuyucu kalmaz: L1 ayrı `tb_dl` kopyasını okur; `dl_sdu`'da kalan eski mesajların yükü okunmaz.
- Başvuru sayacı atomiktir; hakkın SLOT'ta geç bırakılması yükle yarışmaz.

**Köşe durumları:**
- *Üst üste olay:* her saklı SDU, şifrelendiği anahtarın `epoch`'unu taşır. Bir yönün engeli e gelince o yön, `epoch`'u e olan komutun anahtarına geçer; daha eski bekleyen komutları atlar (iptal edilmiş yenilemenin engeli hiç gelmez). Komut, göndericinin ve alıcının etkin `epoch`'larının **küçüğü** ona ulaşınca silinir: geride kalan yön, eski `epoch`'lu verisini eski anahtarla çözmeyi sürdürür. Silinince UP, `UpEvent::Applied {epoch}` yazar; değeri bu küçük değerdir ve ondan eski komutları da kapatır. CP, bir DRB için uygulanmamış iki `ReestablishDrb` varken üçüncüsünü yazmaz; böylece UP'ta en çok 2 bekleyen anahtar bulunur (iptal edilen yenileme + yeniden kurma). UP ayrıca son 4 anahtar kümesini tutar. Yeni anahtar için boş küme yoksa en az SDU'lu kümenin SDU'ları, çağrı başına sınırlı işle çözülür (MAC-I ve şifre `pump`'ta yeni anahtarla konur); bitene kadar `pump` 0 döner.
- *Yönlerin bağı:* Durum raporu gönderilecek AM DRB'de ve ROHC'li DRB'de gönderici, kendi engelinden sonra alıcının engelini de bekler; o zamana kadar `pump` 0 döner. Rapor, yeniden kurmadan sonraki ilk PDU'dur ([323] 5.4.1) ve eski `epoch`'ta alınan son SDU'ları kapsar; ROHC nesnesi iki yönde ortaktır ve alıcının engelinde bir kez sıfırlanır.
- *Yinelenen Msg3:* UE çekişme çözümünü kaçırıp yeni C-RNTI ile yeniden gelirse geçiş yinelenmez, yalnızca UL izni yeniden verilir.
- *UE silme:* `UeKey.generation` değişir; gecikmiş engel ve komutlar atılır, her thread kendi haklarını bırakır.
- *SRB:* PDCP, CP'dedir ve saklı SDU'lar atılır; yeniden şifreleme yoktur. Engel yalnızca anahtar geçiş noktasını belirler.
- *UM DRB:* yeniden şifreleme yoktur; engel, alıcıda sıralama tamponunun boşaltılacağı noktadır (4.5).

**Süre** (hesap): engel, yeniden kurmada komuttan en çok 1 slot sonra, yenilemede Msg3 ile gelir. 77 kB hedef doluluk = 55 paket · 2,04 µs = 112 µs; kalan SDU'lar RLC boşaldıkça işlenir. UP başka taşıyıcıları bekletmez.

#### 9.5.1 Durum uzayı taraması

Protokol, her geçişi bir thread'in tek halka işlemi olan açık durumlu bir modelle tarandı (`tests/ran/handshake_model`). Modelde CP, SLOT, UP ve UE; komut, veri, durum ve olay halkaları (`UpEvent::Applied` dahil); SRB1, SRB2, iki DRB (AM veya UM) ve bunlardan birinin yerine aynı LCID ile eklenen DRB; sonlu halkalar; kayıplı ve sırasız hava vardır. Kopma kuralları (2.10, 2.12, 6.6), rastgele erişim ve çekişme, PDCCH emri, UL kaynak yenileme (2.6), UE bırakma ve C-RNTI'lerin sahipliği de modeldedir. `happens-before` açıkça izlenir: tüketici, sıralamayla bildiği elemanı görmek zorundadır, bilmediğini görmeyebilir. Sonuç bu yüzden x86'nın bellek sıralamasına dayanmaz, Arm'da da geçerlidir.

Her durumda denetlenen:
- yerinde şifrelemede veri yarışı; çift bırakma ve sızıntı
- PDU'nun yanlış RLC varlığına veya askıdaki taşıyıcıya ([331] 5.3.7.2) girmesi, yanlış anahtarla çözülmesi
- aynı anahtar ve COUNT ile iki farklı içerik (SRB'ler ve DL'de UM DRB)
- komutu görülmemiş yeni `epoch`; UP'ta üçüncü bekleyen anahtar; CP'de, bir SRB ilk yenilemenin engelini beklerken başlayan ikinci yenileme
- RLC'nin onayladığı, UE'nin yeniden göndermeyeceği UL mesajının CP'de veya UP'ta; RRC'nin yeniden göndermeyeceği DL SRB mesajının SLOT'ta atılması
- onaylanmış UL SDU'sunu kapsamayan durum raporu; UE'nin sıfırladığı bağlamla sıkıştırılmış başlık (ROHC)
- CP'nin kopma bayrağı ile SLOT'un durumunun ayrışması; iki kez geri konan veya sahipsiz kalan C-RNTI; kilitlenme

**Bitiş:** Tarama sonunda her durumdan bitişe yol olduğu ayrıca denetlenir. Bitişte bütün olaylar bitmiş, halkalar ve kuyruklar boşalmış, haklar bırakılmıştır; AM DRB'lerin iki yöndeki SDU'ları, SRB2'nin UL mesajı ve iki SRB'nin DL mesajları alıcısına varmıştır; UM DRB'nin SDU'ları gönderilmiş veya atılmıştır. UE bırakıldıysa ondan hiçbir şey kalmamıştır. Aranmayanlar:
- Silinen veya değiştirilen DRB'nin yoldaki SDU'ları.
- PDCP'nin eski anahtarla birlikte attığı DL SRB mesajları (4.5): yeniden kurma isteği işlenirken onaylanmamış olanlar ve yenilemenin RRCReconfiguration'ı yazılırken SRB2'de yolda olanlar. RRC, NAS içerenleri yeniden gönderir (`src/ran/rrc/ue`: `keep_undelivered`, `requeue_undelivered`). SRB1'de yolda olan mesaj yenilemede de aranır: UE onu RRCReconfiguration'dan önce alır.
- Yeniden kurma isteği işlendikten sonra `ul_srb`'den okunan eski `epoch`'lu mesaj. 10.2'nin okuma sırası onu istekten önce işletir; model bu sırayı bilmez, daha geniş sıraları gezer.

**"Takılan durum 0"**, her durumdan bitişe en az bir yol var demektir; yolun üstünde yeni bir aksilik (kayıp, kopma, bırakma, erken dolan süre) olamaz. Bitişe gerçekten varılması adil zamanlamaya dayanır: hep atılabilir kalan adım sonunda atılır, hava her iletimi yitirmez. Sonsuz döngü ayrıca aranmaz. gNB yanıt vermezken dolması kesin olan süreler aksilik sayılmaz: `t304`; çekişme süresi ve ardından gelen rastgele erişim sorunu; gNB'nin bıraktığı C-RNTI'de UE'nin bağlantı hatası; yanıtsız PDCCH emri; UL zamanlaması olmayan UE'de 100 DTX; emirleri yeniden başlatan 1,2 s (2.12). Yalnızca bu süreler dolunca düzelen bir sıra hatası bu yüzden ihlal vermez, durum sayısından anlaşılır: yenilemenin RRCReconfiguration'ı `QuiesceBearers`'tan önce yazılırsa R'nin durum sayısı 1526'dan 6 milyonun üstüne çıkar ve tarama modelin 16 C-RNTI'si bitince durur. Unit test bunu durum sınırıyla yakalar.

Tam tarama (R: yenileme; Y: yerel yenileme, yeniden kurma onu iptal ederse yinelenmez, R yinelenir (6.8.6); K: RRC yeniden kurma, E: DRB ekleme, S: DRB silme, D: DRB değiştirme, 6.8.6). DL sütunu DRB başına SDU sayısıdır. "UL verisi" var: her DRB'de bir SDU, SRB2'de bir mesaj; sürekli: DRB'lerin SDU'su hiç bitmez. "DL mesajı": CP'nin yordamlar arasında gönderdiği SRB mesajları:

| Olaylar | DRB SDU'su (DL) | UL verisi | Durum | Geçiş |
|---|---|---|---|---|
| E | 1 + 1 | var | 1 150 015 | 10 264 350 |
| S | 1 + 1 | var | 16 826 256 | 162 059 077 |
| R | 1 + 1 | yok | 12 535 585 | 151 354 469 |
| R | 2 | yok | 3 438 034 | 39 989 593 |
| R | 1 | var | 22 824 128 | 274 204 757 |
| R, DL mesajı: 1 SRB1 | 1 | yok | 329 332 | 3 450 296 |
| K | 1 + 1 | yok | 3 238 178 | 27 756 198 |
| K | 1 | var | 678 626 | 4 949 912 |
| K, K | 1 | yok | 1 170 522 | 8 991 135 |
| R, R | 1 | yok | 4 065 285 | 46 703 352 |
| S, R, E (aynı LCID) | 1 + 1 + 1 | yok | 45 653 734 (önceki model) | 511 542 457 |
| R, K | 1 | yok | 16 082 762 | 163 825 677 |
| R, `t304` | 1 | yok | 6 640 122 | 67 799 527 |
| R, `t304`, DL mesajı: 2 SRB1 | 0 | yok | 888 576 | 6 831 263 |
| R, `t304`, K | 0 | yok | 2 177 673 | 16 571 097 |
| R, R, `t304` | 0 | yok | 564 718 | 4 354 544 |
| K, K | 0 | var | 1 384 820 | 9 560 040 |
| R, K | 0 | var | 70 736 450 | 720 121 927 |
| D | 1 + 1 | var | 3 337 086 | 29 018 435 |
| D, K | 1 + 1 | yok | 2 995 354 | 23 607 147 |
| D, R | 1 + 1 | yok | 5 109 666 | 58 596 053 |
| R, D | 1 + 1 | yok | 2 177 093 | 23 778 510 |
| R, gönderici alıcının engelini bekler | 1 | var | 16 764 061 | 200 579 761 |
| K, K, gönderici alıcının engelini bekler | 1 | yok | 936 453 | 7 082 924 |
| K, K, K | 0 | yok | 214 430 | 1 125 145 |
| K, K, K, K | 0 | yok | 1 867 982 | 11 018 636 |
| K | 0 | sürekli | 38 604 | 224 647 |
| K | 1 | sürekli | 2 834 232 | 23 055 461 |
| K, K | 0 | sürekli | 5 098 844 | 39 705 487 |
| R | 0 | sürekli | 1 000 518 | 11 385 444 |
| Y, K | 0 | yok | 175 819 | 1 323 234 |
| Y, `t304` | 0 | yok | 54 862 | 387 160 |
| R, S | 0 + 1 | yok | 716 423 | 7 405 974 |
| R, S | 0 + 0 | var | 40 035 743 | 454 942 215 |
| R, D | 0 | sürekli | 27 062 129 | 313 603 463 |
| K, DL mesajı: 1 SRB1 + 1 SRB2 | 0 | yok | 7 448 | 25 337 |
| K, K, DL mesajı: 1 SRB2 | 0 | yok | 90 422 | 432 334 |
| R, DL mesajı: 1 SRB1 + 1 SRB2 | 0 | yok | 34 598 | 265 524 |
| R, DL mesajı: 2 SRB2 | 0 | yok | 30 324 | 224 800 |
| R, K, DL mesajı: 1 SRB2 | 0 | yok | 836 452 | 6 268 694 |
| R, `t304`, DL mesajı: 1 SRB2 | 0 | yok | 392 668 | 2 904 717 |
| R, R, DL mesajı: 2 SRB2 | 0 | yok | 1 081 688 | 9 000 410 |
| R, R, `t304`, DL mesajı: 1 SRB2 | 0 | yok | 3 524 774 | 27 604 738 |
| R, DL mesajı: 1 SRB2 | 0 | var | 1 684 595 | 17 235 210 |

"Önceki model": satır; SRB mesajlarının teslimi, askıdaki taşıyıcı, iki anahtar sınırı ve SRB engellerinin sırası modele girmeden önce koşuldu. UL verisi, DL mesajı, kopma ve yeniden kurma içermediğinden bunlardan etkilenmez; yeniden koşulan böyle satırların hepsi önceki sayıları verdi.

UM DRB. COUNT her yeni anahtarda 0'dan başlar; SDU bir kez gönderilir, kaybolan yinelenmez:

| Olaylar | Kopma | DRB SDU'su (DL) | UL verisi | Durum | Geçiş |
|---|---|---|---|---|---|
| K | Msg4 | 2 | yok | 1 114 126 | 6 694 722 |
| K | Msg4 | 1 | var | 3 661 959 | 22 999 988 |
| K, K | — | 2 | yok | 1 337 374 | 7 785 411 |
| R | — | 2 | yok | 82 882 | 665 804 |
| R | — | 1 | var | 1 804 415 | 17 588 385 |
| R, `t304` | — | 2 | yok | 6 708 461 | 53 514 774 |
| R, K | — | 2 | yok | 15 502 208 | 127 446 026 |
| K, ROHC | — | 2 | var | 1 422 788 | 8 212 315 |
| R, ROHC | — | 2 | var | 14 955 096 | 152 047 058 |
| R, S | — | 0 + 1 | yok | 110 941 | 888 079 |
| R, D | — | 2 + 1 | yok | 1 299 422 | 10 656 198 |
| R, R | — | 2 | yok | 3 397 548 | 30 011 068 |

Kopma ve bırakma, her biri herhangi bir anda en çok bir kez (Dtx: 100 DTX; TA: `timeAlignmentTimer`, gNB'de veya UE'de; MaxRetx: `maxRetxThreshold`; Stop: `StopCell`; Msg4: Msg3'ün yanıtı UE'ye ulaşmaz; SR: `sr-TransMax`):

| Olaylar | Kopma | DRB SDU'su (DL) | UL verisi | Durum | Geçiş |
|---|---|---|---|---|---|
| D | Dtx | 1 + 1 | yok | 2 443 567 | 25 219 355 |
| D | Stop | 1 + 1 | yok | 1 810 384 | 14 520 418 |
| D | bırakma | 1 + 1 | yok | 1 057 541 | 9 113 169 |
| R | Dtx | 1 | yok | 3 359 405 | 38 026 930 |
| R | TA | 1 | yok | 2 633 078 | 26 284 670 |
| R | MaxRetx | 1 | yok | 6 904 151 | 73 682 578 |
| R | Stop | 1 | yok | 12 489 165 | 128 249 780 |
| R | bırakma | 1 | yok | 6 930 758 | 73 757 159 |
| R | Dtx | 0 | var | 12 119 094 | 137 764 598 |
| R | bırakma | 0 | var | 30 307 377 | 308 467 674 |
| K | Dtx | 1 | yok | 3 325 572 | 29 843 773 |
| K | TA | 1 | yok | 2 233 592 | 15 000 414 |
| K | MaxRetx | 1 | yok | 2 581 240 | 20 375 347 |
| K | Stop | 1 | yok | 2 729 873 | 21 517 396 |
| K | bırakma | 1 | yok | 2 859 028 | 23 092 672 |
| K | Msg4 | 1 | yok | 750 995 | 5 865 021 |
| K | Msg4 | 1 | var | 19 925 221 | 168 134 815 |
| K | Dtx | 0 | var | 2 691 930 | 22 921 161 |
| K | Stop | 0 | var | 2 312 562 | 15 707 309 |
| K | bırakma | 0 | var | 1 799 139 | 11 788 349 |
| E, K | — | 0 + 1 | var | 17 546 292 | 145 620 119 |
| E | Dtx | 0 + 1 | yok | 11 346 | 71 035 |
| S, K | — | 0 + 1 | yok | 675 822 | 4 891 284 |
| S | bırakma | 0 + 1 | yok | 71 626 | 477 274 |
| R | Dtx, Stop | 0 | yok | 7 373 951 | 61 251 868 |
| R | Dtx, TA | 0 | yok | 709 040 | 6 327 681 |
| R | Dtx, bırakma | 0 | yok | 2 134 378 | 18 738 858 |
| R | MaxRetx, Stop | 0 | yok | 2 957 537 | 21 629 183 |
| R | Stop, bırakma | 0 | yok | 11 846 545 | 93 560 225 |
| R | `t304`, Stop | 0 | yok | 3 504 747 | 26 991 206 |
| R | `t304`, Dtx | 0 | yok | 4 572 119 | 38 585 995 |
| R | `t304`, bırakma | 0 | yok | 7 476 168 | 64 841 997 |
| R | TA, SR + kaynak yenileme | 0 | yok | 6 993 342 | 56 228 476 |
| R | Dtx, SR + kaynak yenileme | 0 | yok | 4 373 198 | 35 354 659 |
| K | Dtx, Stop | 0 | yok | 4 132 947 | 29 737 348 |
| K | Dtx, bırakma | 0 | yok | 4 064 809 | 29 996 989 |
| K | Stop, bırakma | 0 | yok | 4 686 225 | 31 618 878 |
| K | MaxRetx, Stop | 0 | yok | 2 494 215 | 15 713 329 |
| K | Dtx, Msg4 | 0 | yok | 969 923 | 6 970 609 |
| K | Stop, Msg4 | 0 | yok | 735 132 | 4 347 838 |
| K | Dtx + kaynak yenileme | 0 | yok | 164 073 | 951 407 |
| — | TA (iki kez), bırakma + kaynak yenileme | 0 | yok | 3 116 357 | 22 397 506 |

Hepsinde ihlal 0, bitişe ulaşamayan durum 0. En büyük tarama (R, K, UL verisi) 8,8 GB bellek ister.

**Complete ile DRB engelinin yarışı.** `ul_sdu` veya `rlc_status` dolduğu için bir DRB'nin engeli SLOT'ta beklerken SRB1'in Complete'i CP'ye varabilir; SRB'lerin tersine burada bekletme gerekmez. O DRB'nin yeni verisi engelden önce yazılmaz, `pump` engele kadar durur, CP `Applied`'ı ayrıca izler ve silinen DRB'nin engeli düşer. Yarışa girildiği ayrı bir denemeyle doğrulandı: aşağıdaki yapılandırmalarda Complete işlenirken o halkada yer bekleyen DRB engeli bulundu. Tam tarandı, kayıp ve takılma 0:
- `ul_sdu`: R (0, UL sürekli); ardından o DRB'nin silinmesi (R, S; 0 + 0, UL var) ve değiştirilmesi (R, D; 0, UL sürekli)
- `rlc_status`: R (2); ardından silme (R, S; 0 + 1). UM'de ayrıca değiştirme (R, D; 2 + 1) ve ikinci yenileme (R, R; 2)

AM'de `rlc_status` yarışının ardından gelen değiştirme ve ikinci yenileme (R, D ve R, R; DL 2) 6 GB'a sığmadı; yalnızca yürüyüşle sınandı: 90 000'er yürüyüş, 9,7 ve 10,0 milyon adım, ihlal 0.

**Tam taranamayan yapılandırmalar.** Yalnızca rastgele yürüyüşle sınandılar; yürüyüş, tüm durumların gezildiğini göstermez. Her birinde 90 000 yürüyüş, hepsi hedefe ulaştı, ihlal 0:

| Olaylar | DRB SDU'su (DL) | UL verisi | Tarama | Yürüyüş adımı |
|---|---|---|---|---|
| R | 1 + 1 | var | İlk tarayıcı 14 GB sınırında durdu | 8,1 milyon |
| R, `t304` | 0 | var | 10 GB sınırında durdu | 9,9 milyon |
| R, R | 0 | var | 10 GB sınırında durdu | 7,9 milyon |
| R, Stop | 0 | var | 16 GB sınırında durdu | 11,7 milyon |

Tarama sınırları önceki modeldendir. Daha büyük yapılandırmalarda (4 DRB SDU'su, 2–5 olay, 1–2 K, 1 `t304` dolması, araya giren 1–2 DL SRB mesajı; yarısında kopmaların hepsi birlikte) 540 000 yürüyüş, 186,1 milyon adım: hepsi hedefe ulaştı, ihlal 0.

Modelin hatayı yakaladığı, kural bilerek bozularak sınandı. 34 bozmanın hepsi unit testtedir ve bulunur:

| Bozulan kural | Bulunan ihlal |
|---|---|
| Yenilemede DRB ve SRB2, RRCReconfiguration'dan önce sıfırlanır | Eski varlığın UL PDU'su yeni varlığa girer |
| Uyuşmazlıkta komut halkası boşaltılmaz | Komutu görülmemiş yeni `epoch`'lu SDU atılır |
| Yeniden kurmada `l2_cmd` önce yazılır | Engel, UP komutunu görmeden gelir |
| DRB eklemede `up_cmd` önce yazılır | SLOT, tanımadığı `epoch`'lu SDU alır |
| LCID, yenileme olmadan yeniden kullanılır | Eski DRB'nin UL PDU'su yeni DRB'ye girer |
| DL, ilk `tb_ok` PUSCH beklenmeden açılır | `t304` sonrası aynı anahtar ve COUNT ile iki farklı SRB1 mesajı, UM DRB'de iki farklı SDU |
| Eski anahtar kümesi saklanmaz | `t304` sonrası `shortMAC-I` doğrulanamaz |
| Engel, bekleyen komutla değil etkin `epoch` ile karşılaştırılır | Engel atılır, DRB yeni anahtara geçmez |
| Komut, ilk yönün engelinde silinir | Öteki yönün eski `epoch`'lu PDU'su yeni anahtarla çözülür |
| 5. adımda okunan `QuiesceBearers` slot başına ertelenir | Komutu görülmemiş yeni `epoch`'lu SDU atılır |
| Etkin anahtar DRB başına tektir | K, K'de eski `epoch`'lu UL PDU'su yanlış anahtarla çözülür |
| `RadioLinkFailure`, `epoch` taşımaz | Bayrak yeniden kurmadan sonra kalır, sağlam UE bırakılır |
| `StopCell`'den sonra gelen eski `RadioLinkRecovered` işlenir | CP bağlantıyı sağlam sayar, SLOT UE'yi yanıtlamaz |
| Süresi dolmuş TC-RNTI, FIFO'dan geri alınmaz | FIFO'daki TC-RNTI UE'ye bağlanır |
| Yinelenen RRCReestablishment yeni `rrc-TransactionIdentifier` taşır | Aynı anahtar ve COUNT ile iki farklı SRB1 mesajı |
| Eski C-RNTI ilk istekten sonra unutulur | Yinelenen istek tanınmaz |
| Yenileme beklenirken RLC, `maxRetxThreshold`'da durur | RRCReconfiguration UE'ye ulaşmaz, yalnız süre dolması kurtarır |
| `QuiesceBearers {on_arrival = true}` kopmayı bitirir | Bayrak kalır, sağlam sayılan UE bırakılır |
| `RlcMaxRetx`'ten sonra Msg3 yanıtlanır | UE yeniden kurmaz, SDU teslim edilmez |
| `StopCell`'den sonra yenilemenin Msg3'ü yanıtlanır | Bayrak kalır, sağlam UE bırakılır |
| `RlcMaxRetx`'te PDCCH emri Msg3'ten sonra kesilmez | UE RA'yı hep başarılı sayar, yeniden kurmaz |
| Kesilen emir 1,2 s sonra yeniden başlamaz | RA'yı bitmiş sayan UE geri gelmez |
| Yordam sürerken gelen `UlResourcesLost` atılır | UE'nin SR, CSI ve SRS kaynakları geri gelmez |
| `ConfigReleased`'da yalnız etkin C-RNTI geri konur | Bekleyen yenileme C-RNTI'si sahipsiz kalır |
| SLOT, SRB2'nin UL mesajını atar | UE mesajı hep yineler, CP'ye hiç ulaşmaz |
| CP, SRB2'nin UL mesajını atar | Onaylanmış mesaj kaybolur |
| `ResumeBearers` SRB2'yi açmaz | SRB2'nin DL mesajı SLOT'ta kalır |
| Yenilemede engelden önce eski anahtarla DL SRB1 mesajı gönderilir | SLOT geçerken mesaj atılır, UE'ye ulaşmaz |
| Yeniden kurmada `resume_mask` bütün taşıyıcıları açar | DRB PDU'su UE'de askıdaki eski varlığa girer |
| CP, uygulanmamış iki `ReestablishDrb` varken üçüncüsünü yazar | UP'ta üçüncü bekleyen anahtar (K, K, K) |
| `Applied`, önde olan yönün `epoch`'unu taşır | CP bitmemiş komutu bitmiş sayar: UP'ta üçüncü bekleyen anahtar (K, K, K, K) |
| Engel halkada yer beklerken yeni `epoch`'lu UL verisi yazılır | UP, yeni `epoch`'lu veriyi engelden önce alır |
| Bir SRB engeli `ul_srb`'de yer beklerken öteki SRB'nin yeni `epoch`'lu mesajı yazılır | Complete, SRB2'nin engelini geçer: SRB2'nin DL mesajı eski `epoch`'la gider ve SLOT'ta atılır; ikinci yenileme, PDCP ilkinin engelini beklerken başlar |
| Gönderici alıcının engelini beklemez | Durum raporu onaylanmış UL SDU'sunu kapsamaz; ROHC'de UE, sıfırlanmış bağlamıyla başlığı açamaz |

Zararsız bulunan bozmalar; protokol bunlara dayanmaz, kurallar gecikmeyi ve boşa işi önler:

| Bozulan kural | Neden zararsız |
|---|---|
| `pump`, `ReestablishDrb` ile engel arasında durmaz | Eski `epoch`'lu SDU SLOT'ta atılır; AM'de engelden sonra yeniden şifrelenip gönderilir. UM'de kaybolur, kural bunu önler |
| Yeni DRB'nin DL'i açık kurulur | UE, RRCReconfiguration'dan önce tanımadığı LCID'nin alt PDU'sunu atlar ([321] 5.13); AM yineler, UM kaybeder. LCID bu anahtarla ilk kez kullanıldığından eski varlığa girmez (6.8.6) |
| Yinelenen Msg3 kaynak kaybı sayılır | Her biri fazladan bir kaynak yenileme yordamı başlatır; kaynaklar yine gelir |
| Yenileme beklenirken `Dtx` bildirilir | Yenilemenin Msg3'ü `RadioLinkRecovered` yazdırır, bayrak kalkar |
| Yenileme beklenirken `RlcMaxRetx` bildirilir | Msg3 yanıtsız kalır, `t304` dolar, yeniden kurma düzeltir: yalnızca gecikme |
| SRB2'nin DL'i RRCReestablishment ile açılır | CP askıdaki SRB2'ye mesaj yazmaz (6.2) |

Modelin dışında kalanlar:
- RLC bölütleme ve pencereleri; `discardTimer`
- HARQ süreçleri ve NDI: TA dolunca yoldaki PUSCH geçersiz olur, yoldaki DL durur; ötesi `tests/ran/harq`'ta sınanır (2.3)
- Durum raporunun ve ROHC başlığının içeriği: yalnızca raporun onaylanmış SDU'ları kapsadığı ve bağlamın iki uçta birlikte sıfırlandığı aranır
- UP'ın son 4 anahtar kümesi kuralı: modelde SDU, şifrelendiği anahtarı taşır, küme sayısı sınırsızdır
- CP'nin olaylarda çok geride kalması: `l2_evt`'de 5'ten çok olay beklerken (`kMaxEventsBehind`) modelde SLOT havadan UL almaz ve kopma üretmez; gerçek halka 1024 olay alır (10.2)
- `UeL2Config` havuzunun akışı; `ConfigReleased` yalnız C-RNTI'leri geri vermek için vardır
- Başka UE'ler
- Zamanlayıcı değerleri: süreler modellenmez, `t304` yenileme sürerken herhangi bir anda dolabilir, CP UE'yi herhangi bir anda bırakabilir. 6.6'daki 1 s, 5 s ve 10 s'lik süreler ayrı bir modelle tarandı (`guard_model`)
- DL SRB'nin RLC onayının kaybı: onay kayıpsız sayılır; yenilemenin RRCReconfiguration'ına onay hiç gelmez

El sıkışmanın gerçek kodu 13.1'deki TSan testiyle sınanır.


---

## 10. Arayüzler

RAN paketlerinin birbirini gördüğü tek yer `/src/ran/api`'dir. Bu bölümdeki bloklar başlıkların kendisidir: sırayla `gstack::ran` ad alanında, `platform.md` 4'ün ve `phy.md` 6.3'ün bildirimleriyle birlikte g++ 11.4 ile derlenir (x86-64 ve aarch64; `-std=c++20 -Wall -Wextra -Wpedantic`, uyarı 0; ölçüm, Bölüm 14). `phy::` öneki `src/phy/api` türleridir.

Genel kurallar:
- Thread'ler arası mesajlar önemsiz kopyalanabilir, sabit boylu `struct`'tır ve SPSC halkada taşınır; başlıkta `static_assert` ile denetlenir. Aynı thread içindekiler soyut sınıftır.
- Sayılar fiziksel birimdedir (ms, bayt, slot, dB). ASN.1 kodlarına yalnızca `rrc/codec` ve `ngap/codec` çevirir; karşılığı olmayan değer yapılandırma hatasıdır.
- Her halkadaki mesaj `UeKey` taşır. Alıcı, `generation` eşleşmezse mesajı atar ve içindeki `BufferRef`'i bırakır; silinen UE'nin gecikmiş mesajı yeni UE'ye ulaşmaz. Tek istisna `ConfigReleased`'dır (10.3).

### 10.1 Ortak tipler

```cpp
// src/ran/api/types.h
enum class UeIndex : uint16_t {};                                     // 0 … max_ue − 1
using Rnti = uint16_t; using Lcid = uint8_t; using DrbId = uint8_t; using Qfi = uint8_t; using PduSessionId = uint8_t;

inline constexpr size_t   kMaxUe = 32, kMaxDrb = 16, kMaxLc = 2 + kMaxDrb, kMaxHarq = 16, kMaxLcg = 8;
inline constexpr uint16_t kInf16 = 0xFFFF;                            // ms ve sayaç alanlarında "infinity"
inline constexpr uint32_t kInf32 = 0xFFFFFFFF;

constexpr Lcid drb_lcid(DrbId drb) noexcept;                          // drb + 3 (6.8.6)
inline constexpr Rnti kFirstTcRnti = 0x4601, kLastTcRnti = 0xEFFF;    // SLOT dağıtır (2.6)
inline constexpr Rnti kFirstRefreshRnti = 0xF000, kLastRefreshRnti = 0xFFEF;   // CP dağıtır: yenilemenin C-RNTI'si

struct UeKey {                                                        // generation eski mesajı ayıklar
  UeIndex index; uint16_t generation;
  friend constexpr bool operator==(const UeKey&, const UeKey&) = default;
};
inline constexpr UeKey kNoUe{UeIndex{0xFFFF}, 0};                     // UE bağlamı henüz yok
struct BearerId  { UeKey ue; Lcid lcid; uint16_t epoch; };            // epoch: 9.5
struct IpAddress { std::array<uint8_t, 16> bytes; uint8_t len; };     // len: 4 | 16
struct GtpTunnel { IpAddress peer; uint32_t teid; };                  // karşı uç
struct Plmn      { uint16_t mcc, mnc; uint8_t mnc_digits; };          // mnc_digits: 2 | 3
struct Snssai    { uint8_t sst; bool has_sd; uint32_t sd; };

// Taşıyıcı mesajları (10.2)
struct RlcSdu   { BearerId bearer; BufferRef sdu; uint32_t pdcp_sn, arrival_us; };   // dl_sdu, dl_srb; arrival_us: SlotClock::now_ns() / 1000, alt 32 bit
struct RlcRxSdu { BearerId bearer; BufferRef sdu; bool barrier; };    // ul_sdu, ul_srb; barrier: sdu boş, epoch geçiş noktası
struct RlcStatus {                                                    // rlc_status
  enum class Type : uint8_t { Delivered, TxFill, Barrier } type;
  BearerId bearer;
  uint32_t value;                      // Delivered: ardışık teslim edilen (UM: gönderilen veya atılan) son PDCP SN; TxFill: RLC'deki bayt; Barrier: 0
};

// Güvenlik (4.4)
enum class NeaId : uint8_t { Nea0, Nea1, Nea2, Nea3 };
enum class NiaId : uint8_t { Nia0, Nia1, Nia2, Nia3 };
struct SecurityConfig {
  NeaId nea; NiaId nia;
  bool  cipher, integrity;                                            // false: bu yönde uygulanmaz
  std::array<uint8_t, 16> k_enc, k_int;                               // SRB: K_RRCenc, K_RRCint; DRB: K_UPenc, K_UPint
};
```

### 10.2 Halkalar

Türleri `src/ran/api/rings.h`'dedir: `DlSduRing`, `DlSrbRing`, `UlSduRing`, `UlSrbRing`, `RlcStatusRing`, `L2CommandRing`, `L2EventRing`, `UpCommandRing`, `UpEventRing`.

| Halka | Yön | Mesaj | Kapasite |
|---|---|---|---|
| `dl_sdu` | UP→SLOT | `RlcSdu` | 8192 |
| `dl_srb` | CP→SLOT | `RlcSdu` | 512 |
| `ul_sdu` | SLOT→UP | `RlcRxSdu` (veri veya engel) | 8192 |
| `ul_srb` | SLOT→CP | `RlcRxSdu` | 512 |
| `rlc_status` | SLOT→UP | `RlcStatus` | 4096 |
| `l2_cmd` | CP→SLOT | `L2Command` | 256 |
| `l2_evt` | SLOT→CP | `L2Event` | 1024 |
| `up_cmd` | CP→UP | `UpCommand` | 256 |
| `up_evt` | UP→CP | `UpEvent` | 1024 |
| L1–L2 | ↔ | `phy.md` 6.1: `phy_ctl`, `phy_dl`, `phy_ul`, `ind_slot`, `ind_rx`, `ind_ul`, `ind_dl`, `ind_tx` | `phy.md` 6.1 |

- **Dolu halka:** `try_push` `false` dönerse `BufferRef`'in hakkı üreticide kalır. `dl_sdu`: SDU PDCP kuyruğunda bekler. `ul_sdu`, `ul_srb`: AM SDU'yu onaylamaz, eş yeniden gönderir; UM atar (3.3, 3.4); engel atılmaz (9.5). `dl_srb`, komut ve olay halkalarında dolma tasarım hatasıdır, `fatal`.
- **İki halka arasında sıra güvencesi yoktur.** Bir olay, UE'nin ondan önce gönderdiği SRB mesajına bağlı olabilir (ör. RRCReestablishmentRequest, önceki RRCReconfigurationComplete'e). Kural: `ran-cp`, `l2_evt`'den bir olay alır, `ul_srb`'yi sonuna kadar boşaltır, olayı ancak sonra işler. SLOT'un olaydan önce `ul_srb`'ye yazdığı her şey o anda görünürdür (`l2_evt`'nin release/acquire'ı). Ters yönde bağımlılık yoktur. Teslim olayı bu yüzden `epoch` taşır: SRB SN'i her `epoch`'ta 0'dan başlar, eski onay yeni SN'e sayılmaz.
- **`up_evt`'in payı:** `IntegrityFailure` DRB başına saniyede en çok birdir. `Activity`, `IntegrityFailure` ve yinelenen `GtpErrorIndication`, `up_evt`'in yarısından azı boşken yazılmaz ve sayılır; kalan yer bir kez gelen olaylarındır.
- **Tik içi çizelgeleme sırası** 2.1, adım 6'dadır; halkalardan alınan komut ve sonuçların tümü ondan önce işlenir.
- **L1 bildirimleri:** `IPhyPort::poll` sırası `ind_ul`, `ind_dl`, `ind_tx`, `ind_rx`'tir. `ind_tx`'in üreticisi `radio-tx`, derinliği 16, tek içeriği `ErrorIndication{DlTti, SlotMissed}`'dir: DL slotu yayın kesimine yetişmedi, sıfır gönderildi. `ind_dl`'deki `ErrorIndication{DlTti, LateRequest}` ile aynı işlenir (2.3).
- **Uyandırma:** hücre çalışırken `ran-slot`'u yalnızca tik ve `Control` uyandırır (2.1); `l2_cmd` ve `dl_*` halkaları uyandırmaz, tikte boşaltılır. Hücre dururken tik yoktur: CP, `CellState {running = true}` gelene kadar `l2_cmd`'ye her yazışından sonra `ran-slot`'un `Notifier`'ını uyandırır (`Wake::Command`). Adımlı kipte bu uyanma `L1::step` sırasına düşebilir; adımlı sürücü `ran-slot`'u yalnız kendi 2–3. adımında koşturur, `step` sırasında halkalara kimse yazmaz (`platform.md` 3.3). `ran-up` ve `ran-cp`, kendilerine yazan her üretici tarafından uyandırılır; bekleme biçimleri 11'dedir. `ran-slot`, tik sonunda tüketici başına en çok bir `notify()` yapar (11).

### 10.3 Yapılandırma, komut ve olaylar

**Açılış yapılandırması:**

```cpp
// src/ran/api/config.h — açılışta doldurulur, sonra değişmez; bütün thread'ler salt okur
struct TimeAlloc { uint8_t k, start_symbol, n_symbols; };             // k: K0 | K2; eşleme tipi A
struct RrcTimers { uint16_t t300_ms, t301_ms, t310_ms, t311_ms, t319_ms; uint8_t n310, n311; };
struct CellConfig {
  phy::ConfigRequest phy;              // frekans, PCI, TDD, SSB, PRACH; mib'i rrc/cell yazar
  uint8_t  trs_count;                  // periodic_csi_rs'nin ilk trs_count öğesi TRS, sonraki öğe CQI kaynağı, ondan sonrakiler yalnız ayrılır (ZP)
  uint8_t  band;
  Plmn     plmn; uint32_t tac; uint64_t nr_cell_identity;             // 24 ve 36 bit
  StaticVector<Snssai, 8> slices;
  uint8_t  coreset0_index, coreset0_n_rb; uint16_t coreset0_start_rb; // başlangıç: taşıyıcı içi PRB (6.1)
  uint8_t  search_space_zero, css_al4_candidates, css_al8_candidates; // 0, 1, 1 (2.4)
  StaticVector<TimeAlloc, 2> pdsch_alloc;                             // SIB1'deki sıra (2.2)
  StaticVector<TimeAlloc, 8> pusch_alloc;
  uint8_t  pucch_resource_common;                                     // 1 (2.13)
  uint8_t  ra_response_window_slots, ra_contention_resolution_ms, preamble_trans_max, power_ramping_db;
  int16_t  preamble_target_power_dbm, p0_nominal_pusch_dbm, p0_nominal_pucch_dbm, ss_pbch_block_power_dbm, q_rx_lev_min_dbm;
  uint16_t time_alignment_ms;                                         // timeAlignmentTimerCommon
  uint16_t default_paging_cycle_frames, si_modification_period_frames;   // 128, 256
  RrcTimers timers;
  bool     ims_emergency_support;                                     // 6.8.5
};
struct MacConfig {
  bool     ul_proactive_grant;                                        // 2.4
  uint8_t  ul_max_cb_per_slot;                                        // 2.4: 14; cell.ul_max_cb_per_slot
  uint16_t rlf_dtx_count;                                             // 2.12
  uint16_t pf_time_constant_ms;                                       // 100
  float    olla_step_db, olla_target_bler;                            // 0,5; 0,1 (2.9)
};
struct RrcConfig {
  uint32_t inactivity_timer_ms;                                       // 6.4
  uint16_t procedure_guard_ms;                                        // 6.6: 1000
  float    gbr_load_limit;                                            // 2.4.1: 0,7
  StaticVector<NeaId, 4> cipher_order;                                // öncelik sırası (4.4)
  StaticVector<NiaId, 4> integrity_order;                             // Nia0 yalnız testte
};
struct NgapConfig {
  IpAddress amf_address, local_address; uint16_t amf_port;            // 38412
  uint32_t  gnb_id; uint8_t gnb_id_bits;                              // 22 … 32 bit
  std::string ran_node_name;
};
struct N3Config { IpAddress local_address; };                         // 7.3
```

**UE yapılandırması:**

```cpp
// src/ran/api/ue_config.h — tek kaynak: MAC ve RLC bunu uygular, rrc/codec aynı nesneden CellGroupConfig üretir
struct RlcConfig {
  enum class Mode : uint8_t { Am, Um } mode;
  uint8_t  sn_bits;                                                   // AM 12 | 18, UM 6 | 12
  uint16_t t_poll_retransmit_ms, poll_pdu; uint32_t poll_byte;        // yalnız AM
  uint8_t  max_retx_threshold;                                        // yalnız AM
  uint16_t t_reassembly_ms, t_status_prohibit_ms;                     // t_status_prohibit: yalnız AM
  uint16_t discard_ms;                                                // yalnız UM: PDCP discardTimer (3.4)
};
struct FlowQos {                                                      // 2.4.1; DRB'de birden çok akış varsa en sıkı değerler
  uint8_t  five_qi, priority_level;
  bool     gbr, notification_control;
  uint16_t an_pdb_ms, averaging_ms;
  uint8_t  per_scalar, per_exponent;                                  // PER = scalar · 10^−exponent
  uint64_t gfbr_dl, gfbr_ul, mfbr_dl, mfbr_ul;                        // bit/s; non-GBR: 0
};
struct LogicalChannelConfig {
  Lcid lcid; DrbId drb;                                               // drb 0: SRB
  uint16_t epoch;                                                     // yalnız yeni LCID'de okunur (9.5)
  RlcConfig rlc;
  uint8_t  priority, lcg; uint32_t pbr_kbyte_s; uint16_t bsd_ms;      // UE'nin LCP parametreleri (2.7)
  bool     integrity;                                                 // UP bütünlüğü: UL hız sınırına girer (6.7)
  FlowQos  qos;                                                       // SRB'de okunmaz
};
struct DrxConfig {                                                    // 2.11
  bool     enabled;
  uint16_t long_cycle_ms, start_offset_ms, on_duration_ms, inactivity_ms;
  uint8_t  rtt_dl_symbols, rtt_ul_symbols; uint16_t retx_dl_slots, retx_ul_slots;
};
struct UeSchedConfig {
  uint64_t  ambr_dl, ambr_ul;                                         // bit/s; RAN'ın uyguladığı sınır (2.4.1)
  uint32_t  integrity_max_kbps_ul;                                    // 0: sınırsız (6.7)
  uint16_t  time_alignment_ms;                                        // 2.10
  uint16_t  bsr_periodic_ms, bsr_retx_ms;                             // 2.8
  uint16_t  phr_periodic_ms, phr_prohibit_ms; uint8_t phr_change_db;
  DrxConfig drx;
};
struct HarqConfig { uint8_t dl_processes, ul_processes, max_tx; };    // 16, 16, 4 (2.3)
struct PdcchConfig {                                                  // CORESET 1 ve UE arama uzayı 2 (2.4)
  uint8_t  coreset_id, search_space_id; uint64_t coreset_rb_bitmap;   // 6 RB; phy::PdcchPdu.freq_domain_bitmap ile aynı
  uint8_t  coreset_symbols;
  std::array<uint8_t, 5> candidates;                                  // AL 1, 2, 4, 8, 16
  uint16_t dmrs_scrambling_id;
};
enum class McsTable : uint8_t { Qam64, Qam256 };                      // [214] Tablo 5.1.3.1-1, -2
struct PdschConfig {
  McsTable mcs_table; uint8_t max_mimo_layers;                        // 1
  uint8_t  dmrs_type, dmrs_additional_pos; uint16_t dmrs_scrambling_id, data_scrambling_id;
  StaticVector<TimeAlloc, 2> alloc;
};
struct PuschConfig {
  McsTable mcs_table;
  uint8_t  dmrs_type, dmrs_additional_pos; uint16_t dmrs_scrambling_id, data_scrambling_id;
  StaticVector<TimeAlloc, 8> alloc;
  std::array<uint8_t, 3> beta_offset_harq;                            // ≤ 2, 3–11, > 11 bit; [213] 9.3 indeksleri
  std::array<uint8_t, 2> beta_offset_csi1;                            // ≤ 11, > 11 bit
  uint8_t  alpha_scaling;                                             // phy::PuschUci.alpha_scaling ile aynı kod
  int8_t   p0_ue_db; uint8_t alpha_x10; bool delta_mcs;
};
struct PucchResource {
  uint8_t  id, format;                                                // format 0 | 2
  uint16_t start_rb, second_hop_rb;                                   // intraSlotFrequencyHopping hep açık
  uint8_t  start_symbol, n_symbols, n_rb, initial_cyclic_shift;       // n_rb: F2 nrofPRBs (M); initial_cyclic_shift: F0
};
struct PucchConfig {                                                  // 2.13
  uint8_t pucch_index;                                                // u, 0 … 35
  StaticVector<PucchResource, 6> resources;
  StaticVector<uint8_t, 8> set0, set1;                                // kaynak kimlikleri; dizideki yer = PRI
  uint8_t f2_max_code_rate_x100; bool simultaneous_harq_csi;
  StaticVector<uint8_t, 8> dl_data_to_ul_ack;                         // K1 listesi; dizideki yer = DCI alanı
  int8_t  p0_ue_db, delta_f0_db, delta_f2_db;
};
struct SrConfig        { bool enabled; uint8_t pucch_resource; uint16_t period_slots, offset_slots; uint8_t prohibit_ms, trans_max; };
struct CsiReportConfig { bool enabled; uint8_t pucch_resource; uint16_t period_slots, offset_slots; McsTable cqi_table; };
struct SrsConfig {
  bool     enabled; uint8_t symbol, comb, comb_offset, cyclic_shift, c_srs, b_srs;
  uint16_t period_slots, offset_slots, sequence_id;
  int16_t  p0_dbm; uint8_t alpha_x10;                                 // çift sayı, −202 … 24; 0, 4 … 10
};
struct UeL2Config {
  UeSchedConfig sched; HarqConfig harq;
  StaticVector<LogicalChannelConfig, kMaxLc> channels;                // 2 SRB + 16 DRB
  PdcchConfig pdcch; PdschConfig pdsch; PuschConfig pusch;
  PucchConfig pucch; SrConfig sr; CsiReportConfig csi; SrsConfig srs;
};

inline constexpr size_t   kUeConfigs = 4 * kMaxUe;
inline constexpr uint16_t kNoUeConfig = 0xFFFF;
class UeConfigPool {                                                  // sahibi ran-cp; ran-slot yalnız view() çağırır
 public:
  UeConfigPool() noexcept;                                            // bütün öğeler boş
  [[nodiscard]] uint16_t acquire() noexcept;                          // öğe UeL2Config{} olur; kNoUeConfig: boş yer yok
  UeL2Config& edit(uint16_t index) noexcept;                          // yalnız komut yazılmadan önce
  void release(uint16_t index) noexcept;                              // ConfigReleased gelince
  const UeL2Config& view(uint16_t index) const noexcept;
 private:
  struct alignas(kCacheLine) Entry { UeL2Config config; };            // SLOT okurken CP komşusunu yazar
  std::array<Entry, kUeConfigs> entries_;
  StaticVector<uint16_t, kUeConfigs> free_;
};

struct UeCapabilities {                                               // UE-NR-Capability'den çıkarılanlar (6.4, 6.8.4)
  bool     pdsch_256qam, pusch_256qam, voice_over_nr, long_drx, um_short_sn, um_long_sn, pdcp_short_sn;
  bool     rohc_rtp, rohc_udp; uint16_t rohc_max_contexts;            // profil 0x0001, 0x0002
  bool     recommended_bit_rate, delay_budget_reporting;
  uint8_t  max_mimo_layers_dl;
};
```

`UeL2Config` yaklaşık 1,9 kB'dir; halkada kendisi değil `UeConfigPool` dizini taşınır.
- **Sahip `ran-cp`'dir.** `acquire()` ile yer alır, `edit()` ile doldurur, dizini `AddUe` veya `ReconfigureUe` ile yollar. Komut yazıldıktan sonra öğe değişmezdir; SLOT kopyalamadan okur.
- **Geri verme anı:** SLOT dizini son okumasından sonra `L2Event::ConfigReleased {config}` ile döndürür; CP ancak bunu okuyunca `release()` çağırır. Halkanın release/acquire'ı, SLOT'un son okumasını CP'nin yeni yazmasından önceye bağlar. `ConfigReleased`, `generation` eşleşmese de işlenir: UE silindikten sonra gelir.

| Komut | SLOT'un döndürdüğü dizin |
|---|---|
| `ActivateConfig` | O ana kadar etkin olan |
| `ReconfigureUe`, önceki hazırlanmış yapılandırma etkinleşmeden | Yerini aldığı hazırlanmış yapılandırma |
| `RemoveUe` | Etkin ve hazırlanmış olanların hepsi |

- **Boy:** UE başına 4, toplam 128 öğe = 246 kB (hesap: 128 · 1920 B; öğe 1888 B, 64 bayta hizalı). CP, bir UE'nin geri verilmemiş 4 dizini varken yeni `ReconfigureUe` yazmaz, `ConfigReleased` bekler; bu yüzden `acquire()` boş dönmez.

**CP ↔ SLOT:**

```cpp
// src/ran/api/l2.h — CP ↔ SLOT
struct L2Command {
  enum class Type : uint8_t {
    StartCell, StopCell, SetAdmission, SetMib, SetSystemInfo, Page,   // hücre; ue = kNoUe
    CcchResponse, AddUe, ReconfigureUe, ActivateConfig, RemoveUe,     // UE
    QuiesceBearers, ResumeBearers, RemoveBearers                      // taşıyıcı (9.5)
  } type;
  struct Admission     { bool ra_enabled; uint8_t backoff_index; };   // ra_enabled = false: yalnız AMF yokken (2.6); backoff_index: RAR BI'si, 0–13; 0xFF: BI yok
  struct SystemInfo {                                                 // önceden kodlanmış BCCH-DL-SCH
    uint8_t   index;                                                  // 0: SIB1; 1 …: SI mesajı
    uint16_t  period_frames, window_slots;                            // SI mesajında; SIB1'de okunmaz
    bool      at_next_period;                                         // true: Short Message + sonraki değişiklik periyodu (6.1)
    BufferRef sdu;
  };
  struct PagingMessage { uint16_t sfn; BufferRef pcch; };             // sfn: PF; kayıtlar CP'de birleştirilmiştir (2.5)
  struct CcchMessage   { Rnti tc_rnti; bool release_rnti; BufferRef sdu; };   // RRCSetup | RRCReject (release_rnti = true)
  struct UeConfigRef   { uint16_t config; Rnti c_rnti; };             // UeConfigPool dizini; c_rnti: yalnız AddUe
  struct Bearers {
    uint64_t lcid_mask, resume_mask;                                  // bit = LCID; resume_mask: Quiesce'te DL'i açık kalan, on_arrival'da okunmaz
    uint16_t epoch; Rnti rnti;                                        // rnti: Quiesce'te UE'nin yeni C-RNTI'si
    bool     on_arrival;                                              // true: yeni C-RNTI'li Msg3 gelince uygula
  };
  uint32_t seq; UeKey ue;                                             // seq: CP'nin l2_cmd ve up_cmd'de ortak sayacı, yalnız günlük ve izleme
  union {
    Admission     admission;
    uint32_t      mib;                                                // SetMib: 24 bit, SFN alanı 0
    SystemInfo    system_info;
    PagingMessage page;
    CcchMessage   ccch;
    UeConfigRef   ue_config;                                          // AddUe, ReconfigureUe
    Bearers       bearers;
  };
};
struct L2Event {
  enum class Type : uint8_t {
    CellState, UlCcch, ContentionResolved, RadioLinkFailure, RadioLinkRecovered, TimingAlignmentLost, UlResourcesLost,
    SrbDelivered, ConfigReleased, GbrNotFulfilled, GbrFulfilled, LinkRate
  } type;
  enum class RlfCause : uint8_t { RlcMaxRetx, Dtx, TimingAlignment };
  struct Cell          { bool running; phy::ErrorCode error; };       // Start veya Stop'un ControlResponse'u
  struct UlCcchMessage { Rnti tc_rnti; BufferRef sdu; };              // ue = kNoUe
  struct LinkFailure   { RlfCause cause; Lcid lcid; uint16_t epoch; };   // lcid: yalnız RlcMaxRetx; epoch: SRB1'in SLOT'taki epoch'u (6.6)
  struct SrbDelivery   { Lcid lcid; uint16_t epoch; uint32_t pdcp_sn_up_to; };   // SRB'nin ardışık RLC onayı; SN her epoch'ta 0'dan
  struct Rate          { uint32_t dl_kbps, ul_kbps; };                // tüm PRB'lerle, güncel MCS'te; UE başına 1 s'de bir
  uint32_t seq; UeKey ue; SlotPoint slot;
  union {                                                             // RadioLinkRecovered yük taşımaz (2.12)
    Cell          cell;
    UlCcchMessage ul_ccch;
    Rnti          rnti;                                               // ContentionResolved
    LinkFailure   rlf;
    SrbDelivery   srb_delivered;
    uint16_t      config;                                             // ConfigReleased: UeConfigPool dizini
    Lcid          lcid;                                               // GbrNotFulfilled, GbrFulfilled
    Rate          link_rate;
  };
};
```

| Komut | SLOT'ta etkisi |
|---|---|
| `StartCell`, `StopCell` | MAC açılışta `CellConfig.phy`'yi `Config` ile kendisi yollar; bu komutlar Start ve Stop'u (2.1) gönderir. Sonuç `CellState`'tir. CP, NG Setup tamam ve radyo hazır olunca `StartCell` yazar |
| `StartCell` ve `StopCell`'in yanıtı | Start ve Stop, öncekinin yanıtını sırada bekler (en çok 4). Config reddedildiyse `StartCell`'in yanıtı `CellState {false, hata}`'dır. Stop'un `CellState`'i L1'in son sonuçlarından sonra yazılır |
| `StopCell`'den sonra | HARQ durumu silindiğinden CP, her UE'yi 2.12'deki bağlantı hatası gibi işler: bağlam yeniden kurma için 5 s tutulur. SLOT'ta UE'ler 2.12'nin `RlcMaxRetx` sütunundadır, olay yazılmaz. CP, `CellState {running = false}`'a kadar gelen `RadioLinkFailure` ve `RadioLinkRecovered`'ı atar (6.6) |
| `SetAdmission` | RA'yı açar, kapatır; RAR'a BI ekletir. İlkine kadar RA kapalıdır; yeni UE almamak için kullanılmaz (2.6) |
| `SetMib`, `SetSystemInfo` | Önceden kodlanmış ileti. `at_next_period = true` ise SLOT, değişiklik periyodunun sonuna kadar her PO'da Short Message yayınlar ve periyot sınırında yeni içeriğe geçer; sınıra `defaultPagingCycle`'dan az kaldıysa duyuru sonraki periyodun başında başlar, içerik onun sonunda geçer. Bu arada gelen değişiklik aynı sınırda geçer (6.1) |
| `Page` | Verilen PF'de PCCH iletisini yayınlar (2.5) |
| `AddUe` | TC-RNTI'yi UE'ye bağlar, SRB1'i açar, yapılandırmayı etkin yapar; geçiş kipinde (2.4) başlar. RRCSetup'ta `CcchResponse`'tan önce yazılır |
| `CcchResponse` | Msg4'ü CR CE ile birlikte yollar. RRCReject'te UE bağlamı yoktur; onaydan sonra TC-RNTI bırakılır |
| `ReconfigureUe` | Yeni yapılandırmayı **hazırlar** ve geçiş kipini başlatır: yeni LCID'ler `epoch` değeriyle ve DL'i kapalı açılır; yeni PUCCH, SR, CSI ve SRS kaynakları izlenmeye başlar, eskiler de izlenir. `PucchConfig.resources` bağlantı boyunca değişmez. İçinde olmayan LCID'nin DL'i kapanır, varlığı `RemoveBearers`'a kadar durur. CP bunu RRC mesajından önce yazar |
| `ActivateConfig` | `…Complete` gelince: hazırlanan yapılandırma etkin olur, geçiş kipi biter. RRC mesajı gerektirmeyen değişiklikte (yalnız GFBR, MFBR, AMBR) `ReconfigureUe`'nin hemen ardından yazılır |
| `RemoveUe` | HARQ (`HarqRelease`), RLC ve sayaçlar silinir; TC-RNTI aralığındaki RNTI SLOT'un FIFO'suna döner, yenileme aralığındaki dönmez (2.6) |
| `QuiesceBearers`, `ResumeBearers`, `RemoveBearers` | 9.5 |

**CP ↔ UP:**

```cpp
// src/ran/api/up.h — CP ↔ UP
struct PdcpConfig {
  uint8_t  sn_bits;                                                   // 12 | 18, iki yön aynı
  bool     rlc_am, status_report_required;
  uint16_t discard_ms, t_reordering_ms;                               // kInf16: infinity
  uint8_t  rohc_max_cid; bool rohc_rtp, rohc_udp;                     // rohc_max_cid 0: notUsed (4.6)
  bool     sdap_ul_header, sdap_dl_header;                            // SdapConfig ile aynı, AddDrb'den sonra değişmez (5)
};
struct SdapConfig {                                                   // DRB başına (5)
  bool     default_drb; bool ul_header, dl_header;                    // başlıklar AddDrb'den sonra değişmez
  uint64_t qfi_mask;                                                  // bit = QFI; ul_header yoksa tek bit
};
struct UlPerTarget { uint8_t scalar, exponent; uint16_t averaging_ms; };   // 2.4.1: UlPerNotFulfilled'ın ölçütü; averaging_ms 0: bildirim denetimi yok
struct UpCommand {
  enum class Type : uint8_t { AddSession, ModifySession, RemoveSession, AddDrb, ModifyDrb, RemoveDrb,
                              ReestablishDrb, SetUeLimits, RemoveUe } type;
  struct Tunnel      { GtpTunnel ul; uint32_t dl_teid; };              // dl_teid'i CP ayırır (7.3)
  struct DrbConfig   { uint16_t epoch; PdcpConfig pdcp; SdapConfig sdap; SecurityConfig sec; UlPerTarget ul_per; };   // ModifyDrb: epoch, sec okunmaz
  struct Reestablish { uint16_t epoch; SecurityConfig sec; };         // 9.5
  uint32_t seq; UeKey ue; PduSessionId session; DrbId drb;            // seq: L2Command'daki sayaç
  union {
    Tunnel      tunnel;                                               // AddSession, ModifySession
    DrbConfig   drb_config;                                           // AddDrb, ModifyDrb
    Reestablish reestablish;                                          // ReestablishDrb
    uint16_t    epoch;                                                // RemoveDrb
    uint32_t    integrity_max_kbps_dl;                                // SetUeLimits; 0: sınırsız (6.7)
  };
};
struct UpEvent {
  enum class Type : uint8_t { Applied, IntegrityFailure, CountThreshold, UlPerNotFulfilled, UlPerFulfilled,
                              Activity, GtpErrorIndication, N3PathFailure } type;
  uint32_t seq; UeKey ue; PduSessionId session; DrbId drb;            // N3PathFailure: ue = kNoUe
  union {
    uint16_t  epoch;                                                  // Applied: iki yönün de geçtiği en büyük epoch (9.5)
    uint32_t  count;                                                  // IntegrityFailure, CountThreshold: PDCP COUNT
    uint32_t  idle_ms;                                                // Activity: son veriden beri; saniyede bir (6.4)
    IpAddress peer;                                                   // N3PathFailure
  };
};
```

- UP güvenlik anahtarı, DRB'yi kuran veya yeniden kuran komutla gelir; UE geneli ayrı anahtar komutu yoktur. Böylece anahtar ile `epoch` ayrılmaz. `up_cmd` yuvası anahtar taşır; tüketici onu okurken, yeri üreticiye vermeden önce sıfırlar.
- `UpEvent::Applied`, yalnızca `ReestablishDrb` için yazılır (9.5).
- N3 tüneli kabul etmezse (adres ailesi, yer yok) UP hemen, sonra oturum silinene ya da değiştirilene kadar saniyede bir `GtpErrorIndication` yazar. UPF'nin Error Indication'ı tünel başına bir kez bildirilir; RRC, kurulmakta olan oturum için geleni atmaz, bırakmayı yordamın sonuna erteler.
- **`AddDrb` ve akışlar:** bir akış oturumda tek DRB'dedir. Tek istisna DRB değiştirmedir (6.8.6): `SdapConfig`'i aynı oturumdaki bir DRB'ninkiyle bütünüyle aynı olan `AddDrb`, onun yerine geçecek DRB'yi açar. UL iki DRB'den de alınır; DL, eskisinin `RemoveDrb`'sine kadar eskisinden gider, sonra yenisine geçer. Kısmi örtüşme, üçüncü DRB ve aynı oturumda o `RemoveDrb`'den önce ikinci bir değiştirme yasaktır.

**RRC ↔ NGAP** (aynı thread):

```cpp
// src/ran/api/ngap.h — RRC ↔ NGAP, yalnız ran-cp; std::vector ve std::string serbesttir
using Bytes = std::vector<uint8_t>;
struct Guami      { Plmn plmn; uint8_t region; uint16_t set; uint8_t pointer; };
struct FiveGSTmsi { uint16_t amf_set; uint8_t amf_pointer; uint32_t tmsi; };
struct NgapCause {                                                    // [413] 9.3.1.2; value: grubun ENUMERATED sırası
  enum class Group : uint8_t { RadioNetwork, Transport, Nas, Protocol, Misc } group;
  uint8_t value;
};
enum class RadioNetworkCause : uint8_t {                              // gNB'nin ürettikleri
  Unspecified = 0, ReleaseDueToNgranReason = 3, UserInactivity = 20, RadioConnectionWithUeLost = 21,
  RadioResourcesNotAvailable = 22, InvalidQosCombination = 23, FailureInRadioInterfaceProcedure = 24,
  UnknownPduSessionId = 26, UnknownQosFlowId = 27, MultiplePduSessionIdInstances = 28, MultipleQosFlowIdInstances = 29,
  AlgorithmsNotSupported = 30, NotSupported5qi = 34, UpIntegrityNotPossible = 37, UpConfidentialityNotPossible = 38,
  SliceNotSupported = 39, ReleaseDueToPreemption = 46
};
enum class EstablishmentCause : uint8_t { Emergency, HighPriorityAccess, MtAccess, MoSignalling, MoData, MoVoiceCall,
                                          MoVideoCall, MoSms, MpsPriorityAccess, McsPriorityAccess };   // RRC ve NGAP'te aynı sıra
enum class PduSessionType : uint8_t { Ipv4, Ipv6, Ipv4v6 };
enum class UpPolicy : uint8_t { Required, Preferred, NotNeeded };
struct Ambr             { uint64_t dl, ul; };                         // bit/s
struct UeSecurityCapabilities { uint16_t nea_mask, nia_mask; };       // NGAP bit dizisi: en anlamlı bit = NEA1 / NIA1
struct SecurityPolicy   { UpPolicy integrity, confidentiality; uint32_t max_integrity_kbps_ul, max_integrity_kbps_dl; };   // 0: UE azami hızı
struct Arp              { uint8_t priority; bool can_preempt, preemptable; };
struct QosFlowSetup     { Qfi qfi; FlowQos qos; Arp arp; };
struct QosFlowCause     { Qfi qfi; NgapCause cause; };
struct SessionSetup {
  PduSessionId id; Snssai snssai; PduSessionType type; GtpTunnel ul;
  std::optional<Ambr> ambr; std::optional<SecurityPolicy> security;
  std::vector<QosFlowSetup> flows; Bytes nas;
};
struct SessionModify {
  PduSessionId id; std::optional<Ambr> ambr; std::optional<GtpTunnel> ul; std::optional<SecurityPolicy> security;
  std::vector<QosFlowSetup> add_or_modify; std::vector<QosFlowCause> release; Bytes nas;
};
struct SessionRelease { PduSessionId id; NgapCause cause; };

// NGAP → RRC
struct AmfAvailable       { Guami guami; std::vector<Snssai> slices; };          // NG Setup veya AMF Configuration Update
struct AmfLost            { bool release_all; };                                 // SCTP koptu: true; AMF Status Indication: false
struct Overload           { bool active; uint8_t action; uint8_t reduction_percent; };   // action: [413] OverloadAction sırası; 0xFF: yok
struct PagingRequest      { FiveGSTmsi tmsi; uint16_t cycle_frames; uint8_t priority; };   // cycle_frames 0: yalnız hücre değeri; priority 0: yok
struct DownlinkNas        { Bytes nas; std::optional<Ambr> ue_ambr; };
struct ContextSetupRequest {
  Guami guami; UeSecurityCapabilities security; std::array<uint8_t, 32> k_gnb;
  std::optional<Ambr> ue_ambr; std::vector<SessionSetup> sessions; Bytes nas, radio_capability;
};
struct ContextModificationRequest {
  std::optional<std::array<uint8_t, 32>> k_gnb; std::optional<Ambr> ue_ambr;
  std::optional<UeSecurityCapabilities> security; std::optional<Guami> new_guami;
};
struct ContextReleaseCommand  { NgapCause cause; };
struct SessionSetupRequest    { std::vector<SessionSetup> sessions; std::optional<Ambr> ue_ambr; Bytes nas; };
struct SessionModifyRequest   { std::vector<SessionModify> sessions; };
struct SessionReleaseCommand  { std::vector<SessionRelease> sessions; Bytes nas; };
struct CapabilityCheckRequest { Bytes radio_capability; };                       // boş: UE'den alınan kullanılır (6.8.4)
struct ResetUes               { bool all; std::vector<UeKey> ues; NgapCause cause; };   // NG Reset. all: tümü, liste boş; kısmide hiçbiri bilinmiyorsa liste yine boştur
struct NgapToRrc {
  UeKey ue;                                                                      // UE'siz mesajda kNoUe
  std::variant<AmfAvailable, AmfLost, Overload, PagingRequest, DownlinkNas, ContextSetupRequest, ContextModificationRequest,
               ContextReleaseCommand, SessionSetupRequest, SessionModifyRequest, SessionReleaseCommand,
               CapabilityCheckRequest, ResetUes> msg;
};

// RRC → NGAP
struct InitialUeInfo {
  UeKey ue; Bytes nas; EstablishmentCause cause; Plmn selected_plmn;
  std::optional<FiveGSTmsi> tmsi; std::optional<uint16_t> amf_set;               // registeredAMF'ten
};
struct SessionResult {                                                           // kurma ve değiştirme, oturum başına
  PduSessionId id; bool ok; NgapCause cause;                                     // cause: yalnız ok = false
  GtpTunnel dl; bool security_reported, integrity_on, confidentiality_on;        // yalnız kurmada
  std::vector<Qfi> flows; std::vector<QosFlowCause> failed;
};
struct ContextSetupResult        { UeKey ue; bool ok; NgapCause cause; std::vector<SessionResult> sessions; };
struct ContextModificationResult { UeKey ue; bool ok; NgapCause cause; };
struct SessionSetupResult        { UeKey ue; std::vector<SessionResult> sessions; };
struct SessionModifyResult       { UeKey ue; std::vector<SessionResult> sessions; };
struct SessionReleaseResult      { UeKey ue; std::vector<PduSessionId> sessions; };
struct SessionNotify {                                                           // oturum başına (2.4.1, 6.8.3)
  UeKey ue; PduSessionId id;
  std::vector<std::pair<Qfi, bool>> flows;                                       // true: fulfilled
  std::vector<QosFlowCause> released; std::optional<NgapCause> session_released;
};
```

`NgapCause.value` sırası [413] 9.4.5'teki `CauseRadioNetwork` numaralandırmasıdır. UE'nin NGAP kimlikleri `ngap/proc` içindedir; RRC yalnızca `UeKey` görür. Kritiklik ve `CriticalityDiagnostics` (7.2) `ngap/codec`'te kalır.

`UpEvent::Activity {idle_ms, active_drbs}` saniyede bir gelir; `active_drbs`, son bildirimden beri verisi olan DRB'lerin maskesidir. `RrcOptions.drx` ses profilini açar, varsayılan kapalıdır.

### 10.4 Soyut sınıflar

```cpp
// src/ran/api/interfaces.h
// ---- SLOT
class IRlcSink {                                                      // RLC'nin çıkışı; gerçeklemesi mac/slot
 public:
  virtual ~IRlcSink() = default;
  virtual bool on_sdu(const RlcRxSdu&) noexcept = 0;                  // ul_sdu | ul_srb; false: halka dolu; AM: PDU alınmamış sayılır, onaylanmaz; UM: SDU atılır (3.3, 3.4)
  virtual bool on_status(const RlcStatus&) noexcept = 0;              // rlc_status; SRB'de L2Event::SrbDelivered
  virtual void on_max_retx(const BearerId&) noexcept = 0;
};
class IRlcEntity {                                                    // um, am
 public:
  virtual ~IRlcEntity() = default;
  virtual uint32_t pending_bytes(SlotPoint) const noexcept = 0;       // durum PDU + yeniden iletim + yeni
  virtual std::optional<uint32_t> head_arrival_us() const noexcept = 0;   // tümü gönderilmemiş en eski SDU'nun varışı (2.4.1, sınıf B)
  virtual size_t   pull_pdu(std::span<uint8_t> out, SlotPoint) noexcept = 0;   // 0: veri yok veya yer yetmiyor
  virtual void     on_pdu(const BufferView& pdu, SlotPoint) noexcept = 0;
  virtual void     push_sdu(const RlcSdu&) noexcept = 0;              // hakkı üstlenir
  virtual void     tick(SlotPoint) noexcept = 0;
  virtual uint32_t discard_expired(uint32_t now_us) noexcept = 0;     // UM: süresi dolanı atar, Delivered sayar; dönüş: atılan sayısı (3.4). AM: 0
  virtual void     reconfigure(const RlcConfig&) noexcept = 0;        // mode ve sn_bits değişmez
  virtual void     reestablish(uint16_t epoch) noexcept = 0;          // SDU'lar bırakılır, haklar sonraki slotlarda düşer (9.5)
};
class IRlcFactory {                                                   // varlıklar açılışta ayrılır: max_ue · kMaxLc
 public:
  virtual ~IRlcFactory() = default;
  virtual IRlcEntity* open(const BearerId&, const RlcConfig&, IRlcSink&) noexcept = 0;   // nullptr: yer yok
  virtual void close(IRlcEntity*) noexcept = 0;
};
struct LcSchedState {                                                 // DL, LCID başına
  Lcid lcid; const LogicalChannelConfig* config; bool dl_open;        // dl_open: 9.5 Quiesce / Resume
  uint32_t pending_bytes, head_wait_us;
  int64_t  gfbr_dl_tokens, mfbr_dl_tokens, gfbr_ul_tokens, mfbr_ul_tokens;   // bayt (2.4.1)
};
struct UeSchedState {                                                 // politikanın gördüğü; sahibi mac/sched
  UeKey ue; Rnti rnti; const UeL2Config* config;
  bool  fallback_only;                                                // yalnız geri dönüş DCI'sı (2.4)
  StaticVector<LcSchedState, kMaxLc> channels;
  std::array<uint32_t, kMaxLcg> ul_bsr_bytes; std::array<uint32_t, kMaxLcg> ul_wait_us;
  bool     sr_pending; uint32_t ul_granted_bytes;                     // havadaki izinler
  uint8_t  dl_free_harq, ul_free_harq;
  uint8_t  dl_mcs, ul_mcs; int8_t phr_db; uint16_t phr_n_rb;          // OLLA sonrası MCS; PHR ve verildiği PRB
  float    dl_avg_bps, ul_avg_bps;                                    // R_ort (2.4)
  int64_t  ambr_dl_tokens, ambr_ul_tokens, integrity_ul_tokens;       // bayt
  SlotPoint active_from, active_until;                                // DRX etkin aralığı; mac/sched/drx yazar
  bool is_active(SlotPoint) const noexcept;                           // config->sched.drx.enabled değilse true (2.11)
};
class ISchedulerPolicy {
 public:
  virtual ~ISchedulerPolicy() = default;
  virtual void rank_dl(std::span<const UeSchedState>, SlotPoint, StaticVector<UeIndex, kMaxUe>& out) noexcept = 0;
  virtual void rank_ul(std::span<const UeSchedState>, SlotPoint, StaticVector<UeIndex, kMaxUe>& out) noexcept = 0;
};
class IPhyPort {                                                      // phy.md 6.1 halkaları, 6.3 türleri
 public:
  enum class Wake : uint8_t { Tick, Control, Command };               // ind_slot | ind_dl'de Control | hücre durmuşken l2_cmd (10.2)
  virtual ~IPhyPort() = default;
  virtual bool send_control(const phy::PhyControlRequest&) noexcept = 0;   // phy_ctl
  virtual bool send_dl(const phy::DlSlotRequest&) noexcept = 0;       // phy_dl: DlTti + UlDci + TxData, tek eleman
  virtual bool send_ul(const phy::UlTtiRequest&) noexcept = 0;        // phy_ul
  virtual Wake wait(phy::SlotIndication&) noexcept = 0;               // SlotIndication yalnız Tick'te dolar; yeniden çağrılması tikin bittiğini gösterir (adımlı sürücü buna dayanır)
  virtual bool poll(phy::PhyIndication&) noexcept = 0;                // ind_ul, ind_dl, ind_tx (SlotMissed), ind_rx sırasıyla
  virtual void yield() noexcept = 0;                                  // tik sonunda (2.1)
};

// ---- UP
class IPdcpTx {
 public:
  virtual ~IPdcpTx() = default;
  virtual void   on_sdu(BufferPtr, uint32_t arrival_us) noexcept = 0; // varsa SDAP başlığıyla; pencerenin önünde 3, ardında 4 bayt boş
  virtual size_t pump(uint32_t budget_bytes) noexcept = 0;            // dl_sdu'ya yazılan bayt
  virtual bool   work_left() const noexcept = 0;                      // son pump() kendi iş sınırında bitti: hemen yeniden çağrılırsa sürer
  virtual void   on_status(const RlcStatus&) noexcept = 0;            // Delivered, TxFill, Barrier
  virtual void   reconfigure(const PdcpConfig&) noexcept = 0;         // ModifyDrb; sn_bits, rlc_am, ROHC ve SDAP başlıkları değişmez
  virtual void   reestablish(uint16_t epoch, const SecurityConfig&) noexcept = 0;   // komut; engelde uygulanır (9.5)
  virtual uint16_t active_epoch() const noexcept = 0;
};
class IPdcpRx {
 public:
  virtual ~IPdcpRx() = default;
  virtual void on_sdu(const RlcRxSdu&) noexcept = 0;                  // veri veya engel; hakkı üstlenir
  virtual void tick(uint64_t now_us) noexcept = 0;                    // iki yönün saati: t-Reordering ve göndericinin discardTimer'ı
  virtual void reconfigure(const PdcpConfig&) noexcept = 0;
  virtual void reestablish(uint16_t epoch, const SecurityConfig&) noexcept = 0;
  virtual uint16_t active_epoch() const noexcept = 0;
};
class IDrbSink {                                                      // DRB PDCP'lerinin çıkışı; gerçeklemesi up
 public:
  virtual ~IDrbSink() = default;
  virtual void on_drb_sdu(const BearerId&, uint32_t count, BufferPtr) noexcept = 0;   // COUNT sırasıyla, SDAP başlığıyla; COUNT boşluğu: kayıp SDU (2.4.1)
  virtual void on_drb_integrity_failure(const BearerId&, uint32_t count) noexcept = 0;
  virtual void on_count_threshold(const BearerId&, uint32_t count) noexcept = 0;      // 4.5
};
struct DrbPdcp { IPdcpTx* tx; IPdcpRx* rx; };
class IDrbPdcpFactory {                                               // varlıklar açılışta ayrılır: max_ue · kMaxDrb
 public:
  virtual ~IDrbPdcpFactory() = default;                               // iki yön birlikte: alıcı, durum raporunu ve ROHC geri bildirimini göndericiye verir
  virtual DrbPdcp open(const BearerId&, const PdcpConfig&, const SecurityConfig&, IDrbSink&) noexcept = 0;   // iki nullptr: yer yok
  virtual void close(const DrbPdcp&) noexcept = 0;
};
class IFeedbackSink { public: virtual ~IFeedbackSink() = default; virtual void send_feedback(std::span<const uint8_t>) noexcept = 0; };
class IHeaderCompressor {
 public:
  virtual ~IHeaderCompressor() = default;                             // size_t dönüşü: çıktı boyu; 0: hata
  virtual size_t compress(std::span<const uint8_t> ip, std::span<uint8_t> out) noexcept = 0;
  virtual size_t decompress(std::span<const uint8_t> in, std::span<uint8_t> ip, IFeedbackSink&) noexcept = 0;
  virtual void on_feedback(std::span<const uint8_t>) noexcept = 0;
  virtual void reset() noexcept = 0;
};
class ISdap {                                                         // tüm PDU oturumlarının SDAP varlıkları (5)
 public:
  virtual ~ISdap() = default;
  virtual void  set_drb(UeKey, PduSessionId, DrbId, const SdapConfig&) noexcept = 0;   // AddDrb, ModifyDrb
  virtual void  remove_drb(UeKey, PduSessionId, DrbId) noexcept = 0;
  virtual DrbId map_dl(UeKey, PduSessionId, Qfi, BufferPtr& sdu) noexcept = 0;   // varsa DL başlığını öne yazar; eşlemesi yoksa varsayılan DRB; 0: oturumda DRB yok
  virtual std::optional<Qfi> map_ul(UeKey, PduSessionId, DrbId, BufferPtr& sdu) noexcept = 0;   // UL başlığını keser; nullopt: atılır
};
struct GtpRxItem { UeKey ue; PduSessionId session; Qfi qfi; BufferPtr sdu; };       // TEID çözülmüş, başlık atlanmış
struct GtpTxItem { UeKey ue; PduSessionId session; Qfi qfi; BufferView sdu; };
class IN3Sink {
 public:
  virtual ~IN3Sink() = default;
  virtual void on_error_indication(UeKey, PduSessionId) noexcept = 0;
  virtual void on_path_failure(const IpAddress& peer) noexcept = 0;
};
class IN3Port {
 public:
  virtual ~IN3Port() = default;
  virtual bool   add_tunnel(UeKey, PduSessionId, const GtpTunnel& ul, uint32_t dl_teid) noexcept = 0;   // ModifySession: önce remove_tunnel
  virtual void   remove_tunnel(UeKey, PduSessionId) noexcept = 0;
  virtual size_t receive(std::span<GtpRxItem> out) noexcept = 0;      // bir toplu iş; Echo ve hata mesajlarını kendi yanıtlar; 0: soket boş demek değildir (11)
  virtual void   send(std::span<const GtpTxItem>) noexcept = 0;
  virtual void   tick(uint64_t now_us) noexcept = 0;                  // yol denetimi (7.3)
  virtual int    fd() const noexcept = 0;                             // ran-up'ın epoll'u için, seviye tetikli (11)
};

// ---- CP
class ISrbSink {
 public:
  virtual ~ISrbSink() = default;
  virtual void on_srb_sdu(UeKey, Lcid, const BufferView&) = 0;        // doğrulanmış, sıralı RRC mesajı
  virtual void on_srb_integrity_failure(UeKey, Lcid) = 0;             // korumasız gelen SecurityModeFailure da böyle görünür ([331] 5.3.4.3)
  virtual void on_srb_stuck(UeKey, Lcid) = 0;                         // SRB, artık gelemeyecek bir mesajı bekliyor (4.3, 9.3); epoch başına bir kez, UE bırakılır
};
class ISrbPdcp {                                                      // SRB başına bir varlık; on_srb_sdu içinden çağrılabilir, orada yok edilemez
 public:
  virtual ~ISrbPdcp() = default;
  virtual uint32_t send(BufferPtr rrc_pdu) = 0;                       // dl_srb'ye yazar; dönüş: PDCP SN (SrbDelivered ile eşlenir)
  virtual void on_sdu(const RlcRxSdu&) = 0;                           // ul_srb: veri veya engel
  virtual void set_tx_security(const SecurityConfig&) = 0;            // SMC: önce integrity, sonra cipher (6.4)
  virtual void set_rx_security(const SecurityConfig&) = 0;            // COUNT sırasındaki sonraki SDU'dan başlar: SMComplete'ten sonra cipher
  virtual void reestablish(uint16_t epoch, const SecurityConfig&, bool at_barrier) = 0;   // true: yenileme, false: yeniden kurma (9.5)
};
class ISrbPdcpFactory {
 public:
  virtual ~ISrbPdcpFactory() = default;
  virtual std::unique_ptr<ISrbPdcp> create(const BearerId&, ISrbSink&) = 0;   // güvenliksiz başlar
};
class IRrc : public ISrbSink {
 public:
  virtual void on_ngap(const NgapToRrc&) = 0;
  virtual void on_l2(const L2Event&) = 0;                             // UlCcch dahil
  virtual void on_ul_srb(const RlcRxSdu&) = 0;                        // ul_srb; taşıyıcının ISrbPdcp'sine verir
  virtual void on_up(const UpEvent&) = 0;
  virtual void tick(uint64_t now_us) = 0;                             // koruma süreleri, eylemsizlik, paging birleştirme
  virtual void set_radio(bool available) = 0;                         // src/gnb: radyo hazır | durduruluyor (platform.md 1.3)
  virtual void set_admission(bool allowed) = 0;                       // src/gnb: false, radyo bozulmuş: RA açık kalır, RRCSetupRequest reddedilir (2.6)
};
class INgap {                                                         // UE'yi initial_ue'den context_released'a kadar bilir; bu çağrıların içinden IRrc::on_ngap çağırmaz
 public:
  virtual ~INgap() = default;
  virtual void initial_ue(const InitialUeInfo&) = 0;
  virtual void uplink_nas(UeKey, std::span<const uint8_t>) = 0;
  virtual void nas_not_delivered(UeKey, std::span<const uint8_t>, NgapCause) = 0;
  virtual void radio_capability(UeKey, std::span<const uint8_t> container) = 0;
  virtual void capability_check_result(UeKey, bool ims_voice_supported) = 0;
  virtual void context_setup_result(const ContextSetupResult&) = 0;
  virtual void context_modification_result(const ContextModificationResult&) = 0;
  virtual void session_setup_result(const SessionSetupResult&) = 0;
  virtual void session_modify_result(const SessionModifyResult&) = 0;
  virtual void session_release_result(const SessionReleaseResult&) = 0;
  virtual void session_notify(const SessionNotify&) = 0;
  virtual void request_release(UeKey, NgapCause, std::span<const PduSessionId> active) = 0;
  virtual void context_released(UeKey, std::span<const PduSessionId> released) = 0;   // UE eşlemesi silinir; ContextReleaseCommand'a yanıtsa Release Complete
};
```

Çekirdek ağ ile ortak olan, `gstack` ad alanındaki sınıflar:

```cpp
// src/common/sctp/transport.h, src/common/crypto/cipher.h — çekirdek ağ ile ortak
class ISctpHandler {                                                  // yalnız on_readable() içinden çağrılır
 public:
  virtual ~ISctpHandler() = default;
  virtual void on_connected(uint16_t streams) = 0;                    // iki yönde anlaşılan akış sayısının küçüğü; ikinci çağrı: kopma + yeni bağlantı (7.1)
  virtual void on_message(uint16_t stream, uint32_t ppid, std::span<const uint8_t>) = 0;   // baytlar yalnız çağrı süresince geçerli
  virtual void on_closed() = 0;                                       // son çağrı; close()'dan sonra gelmez
};
class ISctpTransport {                                                // tek ilişki; istemci veya kabul edilmiş sunucu ucu
 public:
  virtual ~ISctpTransport() = default;
  virtual void set_handler(ISctpHandler*) = 0;
  virtual bool send(uint16_t stream, uint32_t ppid, std::span<const uint8_t>) = 0;   // false: ilişki yok veya tampon dolu
  virtual void close() = 0;                                           // send()'in kabul ettikleri yine de eşe ulaşır; istisnası aşağıda
  virtual int  fd() const noexcept = 0;                               // epoll için (seviye tetikli); kapanınca −1
  virtual void on_readable() = 0;                                     // EPOLLIN, EPOLLERR, EPOLLHUP
};
class ICipher {
 public:
  virtual ~ICipher() = default;
  virtual void crypt(uint32_t count, uint8_t bearer, uint8_t dir, std::span<uint8_t> data) const noexcept = 0;   // yerinde
};
struct MacJob { uint32_t count = 0; uint8_t bearer = 0, dir = 0; std::span<const uint8_t> message; };
class IIntegrity {
 public:
  virtual ~IIntegrity() = default;
  virtual uint32_t mac(uint32_t count, uint8_t bearer, uint8_t dir, std::span<const uint8_t> message) const noexcept = 0;
  virtual void     mac4(const MacJob (&jobs)[4], uint32_t (&macs)[4]) const noexcept = 0;   // tek anahtar, dört paket
};
```

- `ISctpHandler`'ın her çağrısında `send()` ve `close()` serbesttir. Ucu yalnızca `on_closed()` yıkabilir; `on_connected()` ve `on_message()` içinde yıkmak veya `on_readable()` çağırmak `GSTACK_ASSERT`'tir.
- `close()`'un istisnası: eşin birden çok pakete bölünmüş bir mesajı yarım gelmişse çekirdek ilişkiyi ABORT ile keser ve henüz ulaşmamış mesajlar kaybolur.
- `Ngap(const CellConfig&, const NgapConfig&, std::function<void(int fd)> watch)`: `watch` her yeni ilişkide çağrılır, tanıtıcı seviye tetikli `epoll`'a eklenir, kapanan kendiliğinden çıkar. `set_rrc()` ilk `tick()`'ten önce. `on_readable()`: EPOLLIN, EPOLLERR, EPOLLHUP. `tick(now_us)`: bağlanma ve yanıt süreleri; süre, başlatılmasından sonraki ilk `tick()`'ten sayılır. `IRrc::on_ngap()` yalnız bu ikisinin içinden çağrılır.
- K_gNB'nin her kopyasını onu tutan modül işi bitince siler; `NgapToRrc`'dekini `on_ngap()` dönünce NGAP siler.
- Uçları `src/common/sctp/sctp.h` kurar: istemci `sctp_connect(local_address, address, port, streams = 33)`, sunucu `SctpListener::create(address, port, streams = 33)` ve `accept()`.
- `ran-slot` döngüsü yalnızca `IPhyPort`'u kullanır: `wait` → `poll` boşalana kadar (`Crc`, `RxData`, `Uci`, `Control`, `Error`, `Rach`; `Error` içinde `LateRequest`, `SlotMissed`, `PoolExhausted`, `InvalidPdu`) → `send_dl`, `send_ul` → `yield`. Sahte L1 aynı sınıfı gerçekler.
- Paket başına çağrılan `ICipher`/`IIntegrity`, DRB kurulurken somut tipe bağlanır (`std::variant` + toplu çağrı); sanal çağrı toplu iş başına birdir.
- RLC varlıkları açılışta ayrılır; `AddUe` ve `ReconfigureUe` slot yolunda bellek ayırmaz (`platform.md` 8.2).
- `IRlcFactory`'yi `src/ran/rlc/rlc_factory.h`'deki `RlcFactory(const RlcSizes&, BufferPool& assembly, BufferPool& assembly_large)` gerçekler. Havuzlar `pkt_slot` ve `pkt_slot_large`'dır. AM ve UM varlıklarını aynı fabrika verir: blok payları ve DL SDU kayıtları iki kipte ortaktır, ayrı fabrikalar aynı havuzu iki kez paylaştırırdı. AM'nin STATUS bütçesi de fabrikadadır.
- `RlcSizes` (varsayılan): `entities` (AM; max_ue · kMaxLc = 576), `um_entities` (UM; max_ue · kMaxDrb = 512), `am_window` (8192, 3.5; 2'nin kuvveti), `dl_sdus` (DL SDU taşıyabilen bütün bloklar: `pkt_up`, `pkt_up_large`, `pkt_cp`, `pkt_cp_large`; 16384 + 512 + 1024 + 128 = 18048), `assembly_blocks` (6672) ve `assembly_large_blocks` (472): verilen iki havuzun blok sayısı (9.1). `src/gnb` iki havuzu bu alanlardan kurar; havuz belleği bu sayılardan küçükse kurucu `GSTACK_ASSERT` ile düşer. `assembly_share` (4096) ve `assembly_large_share` (128): bunların en çok kaçı yarım SDU tutar (3.5); havuz paydan küçükse (test) pay bütün havuzdur, tamamlanan SDU'lara ayrı yer kalmaz.
- `TxFill`, değer değiştiyse veya son bildirimden beri `push_sdu()` çağrıldıysa (değer aynı olsa da) `tick()`'te bildirilir; halka doluysa sonraki slotta yinelenir. `pending_bytes()`, pencere durmuşken yeni veriyi saymaz.

---

## 11. Thread gereksinimleri

Atamayı `platform.md` yapar. L2/L3'ün istekleri:

| Thread | İş | Sınır (hedef) | Dayanak |
|---|---|---|---|
| `ran-slot` | MAC, RLC | `SlotIndication`'dan itibaren ≤ 100 µs ortalama, ≤ 300 µs en kötü | `l1-dl` ile aynı CPU'da en kötü slot 520 µs'dir (hesap: 300 + uyanma 20 + `l1-dl` 200): slotu aşar ama sınır ihlali değildir, sonraki tik sıra bekler (`platform.md` 2.4, 2.6). 300 µs art arda en çok 8 tik sürebilir (`phy.md` 6.4). L1'e son teslim T(m) − (270 + `dl_budget_us()`) µs (2.1) |
| `ran-up` | DRB PDCP, SDAP, GTP-U | Halka bekleme ≤ 2 ms; 40 MHz tepe hızında çekirdek kullanımı ≤ %30 | RLC doluluk hedefi 77 kB (4.2) |
| `ran-cp` | RRC, SRB PDCP, NGAP, SCTP, ASN.1 | CCCH → RRCSetup ≤ 5 ms; NGAP → RRC ≤ 10 ms | `ra-ContentionResolutionTimer` 64 ms; RRC 10 ms ([331] 12) |

- `ran-slot`: gerçek zamanlı öncelik, ayrı çekirdek, `ind_slot`'taki tik ve `ind_dl`'deki `Control` ile uyanır (hücre dururken `l2_cmd` ile de, 10.2); diğer bildirimler uyandırmaz, tik işlenmeden önce boşaltılır (2.1). Uyuma futex'i, uyuyan `ran-up` ve `ran-cp`'nin `eventfd`'sine yazma ve `sched_yield()` dışında sistem çağrısı, `malloc`, kilit, günlük biçimlendirme yok.
- `ran-slot`, L1 işçisini beklememelidir. PUCCH ve PUSCH üstü UCI hedefte tik u + 2'de, en geç tik u + 3'te; PRACH en geç tik u + 2'de; PUSCH en geç `pusch_due` tikinde hazırdır. Süre sınırını L1 uygular ve `deadline_hit` bildirir (`phy.md` 5.1, 5.4). 2.3'teki süreç sayısı ve yeniden iletim gecikmesi bu tiklere dayanır.
- **UL alt PDU seli:** bozuk bir UE'nin en kötü yükünü 2.7'deki alt PDU sınırı belirler. Sınırsız okumada tek TB'deki 7040 boş SDU, MAC ve RLC AM'de p99 311 µs sürer ve 300 µs'lik en kötü sınırı tek başına tüketir (ölçüm, R1 denetimi). Sınırla, denenen dört SDU boyunun en kötüsünde (1 baytlık RLC yükü) p99, tek PDU'da (472 alt PDU) 70 µs, slotu paylaşan 8 PDU'da (696) 100 µs'dir (ölçüm: i7-1355U, `taskset -c 2`, OTHER öncelik, `g++` 11.4 `-O3`; `read_ul_control` ve her SDU için RLC AM `on_pdu`, 1000 slot). RLC UM'de tek taşıyıcıya giden 472 alt PDU'nun en kötü düzeni (her bölüt pencereyi ilerletir) ortalama 71 µs, en çok 122 µs'dir; 2 taşıyıcıya dağılınca 74 ve 96 µs, 16 taşıyıcıya dağılınca 124 ve 180 µs (ölçüm: aynı makine ve bayraklar, soğuk önbellek, yalnız `on_pdu`, `ran_rlc_um_bench --benchmark_filter=ReceivedBlock`, 200 slot).
- `ran-slot` ve `l1-dl` i7-1355U'da aynı CPU'da ve eşit önceliktedir (F80), `ran-slot` tik sonunda `sched_yield()` çağırır; LDPC işçisi bu CPU'da çalışmaz (`phy.md` 5.4, 6.4). Orin NX'te ayrı CPU'dadırlar (`orin-nx.md` 6.1).
- **`ran-up` ve `ran-cp` `epoll` ile bekler** (karar): `ran-up` N3 soketini (`IN3Port::fd()`), `ran-cp` SCTP soketini (`ISctpTransport::fd()`), ikisi de halkalarının uyandırması için bir `eventfd`'yi izler; soket ile halka tek yerde beklenir. Uyandırma `FdNotifier`'dır (`src/common/buffer`): `Notifier` ile aynı protokolü kullanır (`platform.md` 4.2; `prepare`, halkaları boşalt, bekle) ve `eventfd`'ye yalnızca bekleyen kayıtlıysa yazar. Uyanık tüketiciye yazan üretici, `ran-slot` dahil, sistem çağrısı yapmaz. **`ran-slot`, tik sonunda tüketici başına en çok bir `notify()` yapar:** önce tikin bütün elemanlarını halkalara yazar. Bir slottaki 32 elemanın her birinde yapılan `notify()` toplam p99'u elemanlar 4 µs arayla yazılırken 63 µs, 1 µs arayla yazılırken 32 µs'dir; sonda tek `notify()` ile 8,3 µs'dir (ölçüm, `FdNotifier` denetimi: i7-1355U, 600 slot; üretici CPU 2'de F80, tüketici CPU 10'da F50).
- N3 soketi seviye tetikli eklenir; EPOLLIN ve EPOLLERR'de `receive()` çağrılır, 0 dönmesi soketin boş olduğunu göstermez. `tick()` en geç 1 s'de bir çağrılır.
- `ran-up`'ın toplu iş boyu ≤ 32 paket.
- `ran-up` turu altı iş türüne bölünür (durumlar, UL, N3 girişi, zamanlayıcılar, `pump`, N3 çıkışı); her birinin payı 100 µs'dir, başlanan iş bitirilir. DRB'ler `pump`'ta 16 kB, N3 çıkışında 8 paketle sırayla gider. ms başına en çok 64 DRB'nin zamanlayıcısı çalışır; 512 DRB'de her DRB'ye 8 ms'de bir sıra gelir. Komutların ayrıca aynı boyda payı vardır: bitmeyen komut sonraki turda sürer. Onu bekleyebilecek mesaj (9.5, 2. kural) o zamana kadar halkasının başında kalır; eski sayılmaz. Dizinini daha yeni bir UE'nin (`generation`) aldığı mesaj beklemeden atılır.
- `ran-cp`: normal öncelik. Diskten okuma ve günlük yazma burada olabilir.
- Thread sayısı bant genişliğinden bağımsızdır. UE sayısı büyüdüğünde `ran-up` UE'lere bölünebilir: durum UE başınadır ve halkalar thread başına ayrılır.

---

## 12. Modüller

```
/src/common
  asn1/      çalışma zamanı, rrc_ ve ngap_ üretilen kod, sarmalayıcı
  crypto/    NEA0–3, NIA0–3, KDF (HMAC-SHA-256)
  gtpu/      başlık codec'i (çekirdek ağ ile ortak)
  sctp/      ISctpTransport gerçeklemesi (çekirdek ağ ile ortak)
  buffer/    havuzlar, BufferPtr, BufferView, SPSC halka
/src/ran
  api/       10. bölüm tipleri ve arayüzleri
  mac/
    pdu/     alt başlık, CE, RAR
    dci/     0_0, 0_1, 1_0, 1_1, boy hizalama
    tables/  MCS, TBS, CQI, BSR, TDD/K1/K2
    ra/      Msg1–Msg4
    harq/    DL/UL süreçleri
    sched/   ızgara, PDCCH, PUCCH, politika, bağlantı uyarlaması, TA, güç
  rlc/       um, am
  pdcp/      tx, rx, durum raporu, rohc/ (librohc uyarlayıcısı)
  sdap/
  gtpu/      N3 uç noktası
  up/        ran-up döngüsü: komutlar, epoch, engel, pump
  rrc/
    codec/   ASN.1 ↔ iç yapı
    cell/    MIB, SIB1, SI
    ue/      durum makinesi, yapılandırma üretici, yeniden kurma
  ngap/
    codec/
    proc/    yordamlar, UE bağlamı eşleme
```

`src/ran` kitaplıktır; `gstack-gnb` uygulaması (kurulum, thread'ler, yapılandırma, radyo ön ucu) `src/gnb`'dedir (`platform.md` 3.5, 9). `buffer/`, `Result`, log ve zamanlayıcı çarkı `platform.md` 4'tedir.

| Modül | Bağımlılık |
|---|---|
| `common/*` | — |
| `ran/api` | common/buffer, `phy/api` |
| `mac` | api |
| `rlc` | api |
| `pdcp`, `sdap` | api, crypto |
| `ran/gtpu` | api, common/gtpu |
| `up` | api |
| `rrc` | api, asn1, crypto |
| `ngap` | api, asn1, crypto, sctp |
| `src/gnb` | tümü |

Modüller birbirinin iç başlığını kullanmaz; yalnızca `ran/api` ve `common` görünür. Çalışırken kurulan varlıklar bu yüzden fabrikalardan alınır (`IRlcFactory`, `IDrbPdcpFactory`, `ISrbPdcpFactory`); nesneleri `src/gnb` birleştirir. Tablonun makinece okunan hali `src/ran/CMakeLists.txt`'tedir: `GSTACK_RAN_DEPS_*` `src/ran` içindeki yolları, `GSTACK_RAN_LIBS_*` `src/common`'un ayrı kitaplıklarını (asn1, crypto, gtpu, sctp) sayar. CMake yapılandırırken üç şeyi denetler: `#include`, bağlantı ve derlenen kaynak dosyalar.

`rrc/cell`, `cell`, `mac`, `rrc`, `security`, `ngap` bölümlerini ve `n3.address`'i okur; öteki anahtarlar `src/gnb`'nindir. SIB2'nin periyodu ve penceresi `CellConfig`'te değil, `rrc/codec`'in `SiConfig`'indedir. NGAP'in `UERadioCapability`'si `UERadioAccessCapabilityInformation`'dır ([331] 11.2.2); üretilen modülde olmadığından zarfı `rrc/codec` elle kodlar.

Paralel geliştirme:

| Aşama | Paralel işler | Ön koşul |
|---|---|---|
| 0 | `ran/api` + `common/buffer` (tek iş) | `phy/api` |
| 1 | asn1; crypto; common/gtpu; sctp; mac/pdu; mac/dci + tables; rlc/am; sdap | 0 |
| 2 | mac/sched + harq; mac/ra; pdcp; ran/gtpu; rrc/codec + cell; ngap/codec | 1'in ilgili kısmı |
| 3 | rrc/ue; ngap/proc | 2 |
| 4 | `src/gnb`; uçtan uca veri | 3 |
| 5 (VoNR) | rlc/um + pdcp/rohc; mac/sched GBR + DRX; rrc/ue + ngap/proc: Modify, anahtar yenileme, Capability Check | 4 |

Aynı aşamadaki işler ayrı dizinlere yazar. RLC, PDCP ve MAC birbirini yalnızca 10. bölümdeki arayüzlerle görür; bu yüzden sahte karşı uçlarla ayrı ayrı bitirilebilir.

---

## 13. Doğrulama

### 13.1 Birim testleri

| Katman | Test | Kabul |
|---|---|---|
| MAC PDU | Kodla→çöz; ayrılmış LCID, L taşması, kesik PDU | Çökme yok; [321] biçimleriyle bayt eşitliği (elle kurulmuş örnekler) |
| DCI | Alan sırası ve boy; [212] 7.3.1.0 hizalama, 20 ve 40 MHz | Boylar iki DCI'da eşit |
| TBS | [214] 5.1.3.2 | `phy.md` 5.2'deki 10 FRC yüküyle eşitlik |
| Zamanlayıcı | 10⁶ slot benzetimi: rastgele UE, HARQ hatası, SR/BSR | Çakışan PRB/REG/PUCCH yok; K1/K2 sınırları; onay sırası ve UL izin sırası (2.2); aday/CCE sınırı; UL slotunda ΣC ≤ `ul_max_cb_per_slot` (14 ve 8 ile); SSB slotunda, eşlenmiş PRB'lerle, SSB'ye değen PDSCH 0 (k_SSB = 0 ve > 0) |
| HARQ algılama durumları (2.3) | Sahte L1: rastgele `Dtx`, `NotProcessed`, CRC hatası, `PoolExhausted`; `CrcEntry` k*'da, `UciEntry` u + 3'te | Her durumda RV, NDI ve `new_data` 2.3 tablosundaki gibi; `NotProcessed` ve geciken `UciEntry` OLLA, AL ve DTX sayacını değiştirmez; dolu DL süreci ≤ 12 |
| `handle` eşlemesi (2.3) | Süren çözme varken `HarqRelease`, aynı istekte sürecin yeniden kullanımı, UE silme ve ekleme, geciken `CrcEntry` ve `UciEntry` | Eski sonuç hiçbir sürece yazılmaz; açık kayıt ve sızan `BufferRef` 0 |
| Kaçan DL slotu (2.3) | Rastgele `LateRequest`, `SlotMissed`; dolu `ind_tx` | TB kaybı yok; NDI ve kod kitabı boyu UE modeliyle aynı; OLLA, AL ve DTX sayacı değişmez |
| `UeConfigPool` (10.3) | Üst üste yapılandırma, etkinleşmeden değiştirme, UE silme; TSan | Her dizin tam bir kez döner; okunurken yazılan öğe yok |
| RLC | Kayıp, sıra bozulması, tekrar, bölütleme | Veri bütünlüğü; [322] durum değişkenleri |
| PDCP | COUNT sarması, sıralama, yeniden kurma (SRB, UM, AM), bütünlük hatası; MAC-I'nin şifreli olduğu | [323]; şifreli PDU, OpenSSL ile kurulmuş bağımsız örnekle bayt düzeyinde aynı |
| Yeniden kurma el sıkışması (9.5) | SLOT, UP, CP ayrı thread'lerde, sahte UE; doygun AM trafiği altında 10⁵ olay: yeniden kurma, yenileme, `t304` dolması, DRB ekleme/silme; dolu halka; x86 ve Arm | TSan'da yarış yok; kayıp ve yinelenen SDU yok; anahtar ve COUNT başına tek içerik; eski C-RNTI'li PDU yeni varlığa girmez |
| UL kaynak düzeni (2.13) | 32 UE, 20 ve 40 MHz, 10⁶ slot | PUCCH, PUSCH, PRACH RE'leri çakışmaz; UE başına slotta en çok bir PUCCH |
| Bağlantı kopması (2.12) | Sahte UE: `Dtx`, `TimingAlignment`, `RlcMaxRetx`, `StopCell`; UL verisi olan ve olmayan UE; kopukken gelen NGAP isteği; `RadioLinkRecovered` ile `RemoveUe`'nin yarışı | İlk ikisinde taşıyıcılar bozulmadan 90 ms içinde döner; diğer ikisinde C-RNTI CE'li ilk Msg3'ten sonra 1,2 s PDCCH 0, UE yeniden kurar; Msg3'ü beklenen RA varken yazılan emir 0; bekleyen yordam kurtulunca tamamlanır |
| Kaynak yenileme (2.6) | `sr-TransMax` ve `timeAlignmentTimer` aşımı | Complete'e kadar yalnızca geri dönüş DCI'sı; sonra SR ve CSI geri gelir |
| ROHC | IPv4/IPv6 × RTP/UDP; %0–10 kayıp, sıra bozulması; bağlam yenileme | Açılan paket içerik olarak aynı; çalışmada bellek ayırma 0 |
| GBR | Doygun veri + N ses akışı; MCS düşüşü; kabul sınırı | GFBR tutar; paketlerin ≥ %98'i AN PDB içinde ([23501] 5.7.3.4); MFBR aşılmaz |
| DRB kimliği | 100 ardışık çağrı, tek bağlantı | Aynı K_gNB'de (kimlik, COUNT) ve LCID yinelenmez; anahtar yenilenir |
| Kripto | [401] C.1 (EEA2), C.2 (EIA2), C.4 (EIA1); UEA2 [501] D.4; OpenSSL ile rastgele karşılaştırma | Bayt eşitliği |
| RRC, NGAP | Durum makinesi: her durumda her mesaj | Tanımsız geçiş yok |
| Havuz, halka | Çok thread'li yük, TSan | Veri yarışı yok |

Tüm çözücüler (MAC, RLC, PDCP, SDAP, GTP-U, ASN.1) ASan + UBSan altında bulanık test edilir.

### 13.2 ASN.1

- pycrate ile bağımsız kodlanan mesaj kümesi (34 mesaj; UTF8String'li adlar, iki SIB1, 201 bant birleşimli UE-NR-Capability dahil): çöz → kısıt denetimi → yeniden kodla → bayt eşitliği.
- Sonraki sürümün içeriği (pycrate'in Rel-18 modülleriyle 10 mesaj): çözülür, bilinmeyen değerler bildirilir; bilinmeyen NGAP yordamı `unsupported` döner.
- Gerçek AMF ve telefon mesajları kaydedilip kümeye eklenir.
- asn1c yükseltmesinde küme + 1 saat bulanık test yinelenir.

### 13.3 Bağımsız karşı uçlar

| Karşı uç | Neyi doğrular | Destek kanıtı |
|---|---|---|
| **OAI nrUE**, etiket `2026.w51` (`c5d3ed26ded2`) | MAC, RLC, PDCP, SDAP, RRC, RA, yeniden kurma; L1 ile birlikte | SA, FR1 30 kHz, 5–100 MHz, TDD, RRC/PDCP/SDAP, bütünlük ve şifreleme ([OAI-F]); NEA1/2 ve NIA1/2 kaynak dosyaları ([OAI-P]); ZMQ radyo ve n78 106 PRB örneği ([OAI-Z]) |
| **Open5GS** 2.8.0 | NGAP, N3 GTP-U, UP güvenlik politikası | Bütünlük NIA2/NIA1/NIA0, şifreleme NEA0/1/2 sırası ([O5GS-AMF]); `security_indication` ([O5GS-SMF]) |
| **free5GC** 4.3.0 | NGAP, N3 GTP-U | NIA2, NEA0/NEA2 ([F5GC]) |
| **gStack çekirdeği** | N2/N3 uçtan uca | Bağımsız sayılmaz; yalnızca gerileme |
| **Wireshark** | Kaydın bağımsız çözümü | NR RRC, NGAP, MAC-NR, RLC-NR, PDCP-NR çözücüleri; PDCP'de NEA2 çözme, NIA2 doğrulama ([WS]) |
| **Telefon** | Tümü | Mevcut |

OAI'de haftalık etiket kullanılır, çünkü ZMQ radyosu (`radio/zmq`) v2.4.0 sürümünde yoktur, `2026.w51`'de vardır (iki etiketin dosya ağacı).

Kullanılmayanlar: srsUE yalnızca 15 kHz SCS ve FDD destekler ([SRSUE]); n78 30 kHz için uygun değildir. UERANSIM radyo katmanlarını benzetmez ([UERANSIM]); yalnızca çekirdek testinde kullanılır.

Wireshark için MAC PDU'ları, MAC-NR çözücüsünün UDP çerçevelemesiyle `pcap`'e yazılır (`packet-mac-nr.c`; varsayılan kapalı sezgisel çözücü). `pcap`: LINKTYPE_RAW, IPv4/UDP, port 52000; `tshark --enable-heuristic mac_nr_udp`. NEA1/NEA3 çözme, Wireshark'ta derleme seçeneğine bağlıdır; doğrulama bu algoritmalarda OAI nrUE ile yapılır.

### 13.4 Kabul sırası

1. NGAP + GTP-U: Open5GS ve free5GC ile NG Setup, kayıt (sahte UE), oturum, veri, bırakma, reset.
2. L1 + L2 + L3: OAI nrUE, ZMQ, 20 MHz: kayıt, PDU oturumu, `ping`, iperf3 iki yön; NEA0/1/2 × NIA1/2.
3. Aynı, 40 MHz; hedef DL ≥ 0,9 · 153,9 = 138 Mb/s, UL ≥ 0,9 · 32,4 = 29 Mb/s (64QAM; 2.13).
4. Hata yolları: PUCCH/PUSCH kaybı ekleyen ZMQ kanalı; RLF ve yeniden kurma; 1000 bağlan/ayrıl; 24 saat trafik.
5. Telefon, kablolu zayıflatıcı ile, sonra havadan: kayıt, internet, idle, paging, uçak modu 50 kez.
6. VoNR taşıyıcıları (IMS uygulaması `ims.md`'deki testlerden bağımsız): OAI nrUE ile iki PDU oturumu, RLC UM ve PDU Session Modification ([OAI-F] üçünü de listeler); sonra Open5GS (VoNR desteği bildirir, [O5GS-F]) ve gStack çekirdeği ile 5QI 1 ve 5QI 2 akışı ekleme/silme, 500 kez.
7. Telefonla VoNR: `ims.md` kabul sırası; bu sırada doygun DL/UL veri, idle'dan çağrı alma, 1 saatlik çağrı, art arda 40 çağrı (anahtar yenileme).

Her adımda kayıt Wireshark ile çözülür; "Malformed" veya bütünlük hatası sıfır olmalıdır.

---

## 14. Ölçümler

Koşul: i7-1355U, çekirdek 6.8.0-149-generic, `taskset -c <cpu>` ile tek çekirdek. Kaynaklar depoda değildir; sonuçlar kapasite kestirimidir.

| Ölçüm | Komut / koşul | Sonuç |
|---|---|---|
| asn1c üretimi | commit `2483a016`, 8.2 bayrakları | RRC ve NGAP hatasız; `gcc 11.4 -O2` ile 3090 dosyada 0 derleme hatası |
| ASN.1 karşılaştırma | pycrate çıktısı → çöz → kısıt denetimi → kodla | 28/28 bayt eşit: 14 temel mesaj; PCCH, UL-CCCH (yeniden kurma isteği), DL-DCCH (ROHC, `masterKeyUpdate`; 89 B), CellGroupConfig (UM, DRX, `reconfigurationWithSync`; 70 B), Modify Request Transfer, PDU Session Resource Modify (372 B), UE Context Modification, Paging; `Extended-RANNodeName` ×2, `Extended-AMFName` ×2; SIB1 20 ve 40 MHz (88 B) |
| Aynı küme, v1.5.3 (SIB1'ler hariç) | aynı | 24/26: UTF8String'li iki ad hatalı |
| ASN.1 çözme + serbest bırakma / kodlama, CPU 3 | `./b2r msgs`, `./b2n msgs`, `./b3r msgs`; makine başka işlerle yüklü, 3 koşunun en iyisi | MIB 439/243 ns; SIB1 (68 B) 6167/3571 ns; RRCSetup 691/399 ns; RRCReconfiguration (128 B) 2433/1337 ns; CellGroupConfig (49 B) 5306/3024 ns; ICS Request (198 B) 4980/4006 ns. Aynı koşulda v1.5.3'e göre çözme en çok %8, kodlama en çok %22 yavaş |
| Kısıt denetimi (iç içe içerik dahil), CPU 3 | `asn_check_constraints_with_syntax` | SIB1 0,4 µs; ICS Request 2,4 µs; RRCReconfiguration (128 B) 5,4 µs |
| ASN.1 sarmalayıcısı (`src/common/asn1`, `dev`): çözme + denetim + bırakma / denetim + kodlama | `taskset -c 2 ./bench`; makine başka işlerle yüklü, CPU 2 2,6 GHz; 4 koşunun en iyisi | MIB 0,48/0,40 µs; SIB1 40 MHz (88 B) 10,8/7,3 µs; RRCSetup 3,8/3,7 µs; RRCReconfiguration (128 B) 9,3/8,2 µs; ICS Request (198 B) 7,8/7,5 µs; UE-NR-Capability, 201 bant birleşimi (5096 B) 489/260 µs. Değerler, bırakılan belleğin silinmesinden (8.2) öncedir; silmeyle çözme aynı koşulda SIB1'de 12,0 → 13,6 µs, 5096 baytlık yetenekte 580 → 743 µs |
| ASN.1 bulanık test | commit `2483a016`, ASan + UBSan, 8 tip, 10 koşu × 45 s, 52,2 milyon girdi | Çökme ve tanımsız davranış yok |
| AES-CTR | `openssl speed -evp aes-128-ctr -bytes 1400 -seconds 1` | CPU 0: 10,8 GB/s; CPU 6: 8,9 GB/s |
| AES-CMAC | `openssl speed -cmac aes-128-cbc -bytes 1400 -seconds 1` | CPU 0: 2,2 GB/s; CPU 6: 1,3 GB/s |
| Kendi NEA ve NIA çekirdekleri | `g++ 11.4 -std=c++20 -O3 -march=x86-64-v3 -mtune=alderlake`; makinede başka ağır iş yokken `taskset -c 2` (P), `-c 7` (E); 200 paketlik 200 grubun ortancası; saat `scaling_cur_freq`; aynı koşuda OpenSSL EVP CTR ve `CMAC_Init(ctx, NULL, …)` | OpenSSL ile 20 000 rastgele pakette (9000 B'ye kadar) 0 fark; süreler 4.4'te. NIA2 4'lü grup, 1400 B, paket başına: P 340, E 493 ns. 64 / 300 / 1400 B: NEA1 P 228 / 494 / 1727, E 364 / 808 / 2557 ns; NIA1 P 196 / 270 / 492, E 319 / 425 / 722 ns |
| OpenSSL CMAC kullanım biçimleri | `g++ -O2 -std=c++20 -lcrypto`; `taskset -c 2`, `-c 7`; 20 000 paket × 15 yineleme, 3 koşu, en iyi değer; 64 / 300 / 1400 B | P: `CMAC_Init(ctx, NULL, …)` 118 / 266 / 888 ns, `EVP_MAC_init` yalnız anahtarla 275 / 464 / 1102 ns, `EVP_MAC_CTX_dup` 222 / 382 / 1018 ns, `EVP_MAC_init` anahtar + parametreyle 515 / 749 / 1389 ns. E: 153 / 360 / 1265, 383 / 557 / 1318, 328 / 495 / 1259, 763 / 937 / 1695 ns. Dördünün çıktısı aynı |
| 9.5 durum uzayı taraması | `tests/ran/handshake_model`: `handshake_scan --table base`, `more`, `srb`, `um`, `links`, `pairs`; `--table walks --seed 1`, `2`, `3` | 9.5.1'deki tablolar |
| `ran/api` başlıkları (10) | `src/ran/api`, `tests/ran/api/api_test.cpp`'deki `static_assert`'ler; `g++` 11.4, `clang++` 14 ve `aarch64-linux-gnu-g++`, `-Werror` | Uyarı 0. Boylar (`GSTACK_BUFFER_CHECK` = 0): `RlcSdu`, `RlcRxSdu` 32, `RlcStatus` 16, `L2Command` 40, `L2Event` 48, `UpCommand` 88, `UpEvent` 36, `UeL2Config` 1888, `UeConfigPool` 246 080 B |
| `handle` eşlemesinin modeli (2.3) | `python3`, tam tarama: 6 TB, 4 kayıt | 55 203 durum, 143 357 geçiş, ihlal 0 |
| NIA2 vektörleri | [401] C.2 küme 2, 5, 8 (bayt hizalı) | 3/3 doğru |
| NEA2 vektörü | [401] C.1 küme 1 | Tam baytlar doğru |
| ROHC | librohc 2.3.0, `gcc -O2`, 100 000 paket, kayıp %0 ve %5, IPv4/IPv6, RTP/UDP | 8/8 koşuda alınan tüm paketler doğru; CPU 2: sıkıştırma 263–458 ns, açma 219–257 ns; CPU 6 (IPv6 UDP): 702 / 370 ns |
| TB toplama kopyası | 13062 B, soğuk 1400 B paketlerden | CPU 2: 2875 ns; CPU 6: 2910 ns |

OpenSSL 3.0.2'de `EVP_MAC_init(ctx, NULL, 0, NULL)`, CMAC durumunu sıfırlamaz (gözlem: 20 000 paketin 19 999'unda yanlış MAC). `CMAC_Init(ctx, NULL, 0, NULL, NULL)` sıfırlar ve anahtarı korur; test referansı bunu kullanır.

---

## 15. Açık noktalar

**Kullanıcı kararı gerekenler:**

| # | Konu | Belgedeki varsayım |
|---|---|---|
| K1 | ASN.1 metni ve üretilen kod herkese açık depoya konacak mı? 3GPP metninin yeniden dağıtım koşulu incelenmedi | Hayır; derlemede indirilir, SHA-256 ile doğrulanır (derleme için internet gerekir) |
| K2 | `inactivity_timer` (telefonun boşa düşme süresi) | 10 s |
| K3 | OAI nrUE, Open5GS, free5GC ve Wireshark'ın test makinesine kurulması | Kurulur; olmadan bağımsız doğrulama yapılamaz |
| K4 | Acil çağrı (IMS emergency) istenecek mi? | Hayır; `ims-EmergencySupport` yayınlanmaz |
| K5 | librohc (LGPL-2.1) bağımlılığı uygun mu? | Evet; dinamik bağlanır |

**Doğrulanamadı:**
- Doğrulanamadı: Telefonların yalnızca MIB + SIB1 yayınlayan hücrede kalıcı kamp yapması. SIB2 yayını bu yüzden yapılandırmayla açılabilir.
- Doğrulanamadı: Kendi ZUC çekirdeğinin hızı; yazılmadı (3. aşama).
- Doğrulanamadı: Kartın gürültü sayısı (NF = 10 dB varsayımı) ve anten çıkış gücü (0 dBm örneği). SIB1'deki dört güç alanı ölçümden sonra 6.1 formülleriyle yeniden hesaplanır.
- Doğrulanamadı: 9.5'teki el sıkışmanın gerçeklemesi. Protokol modeli tarandı (9.5); kod yazılınca 13.1'deki TSan testiyle sınanacak.
- Doğrulanamadı: Kendi AES çekirdeğinin Arm arka ucunun hızı; 4.4'teki süreler x86'dadır.
- Doğrulanamadı: Telefonların [306] 4.2.7.10'daki zorunlu PUCCH birleştirme özelliklerini 2.13 düzeninde beklendiği gibi uyguladığı; ilk telefon testinde ölçülür.
- Doğrulanamadı: 11. bölümdeki tüm thread sınırları; üretim kodu yokken ölçülemez.
- Doğrulanamadı: L1'in son teslim tikleri (PUCCH ve UCI: hedef u + 2, kesin u + 3; PRACH: u + 2; PUSCH: `pusch_due`; `phy.md` 5.1, 5.4); HARQ ve RA zaman çizelgesi bunlara dayanır. PUSCH sınırı aşılırsa çözme kesilir (`deadline_hit`), çizelge bozulmaz.
- Doğrulanamadı: 5QI başına paket gecikme bütçesinin tek hücrede karşılanması; UPF ve radyo birlikte ölçülmeli.
- Doğrulanamadı: UE-NR-Capability çözücüsünün gerçek telefon yetenekleriyle davranışı; sınama yapay mesajlarla yapıldı.
- Doğrulanamadı: Rel-19 tabanlı Open5GS'in Rel-17 NGAP mesajlarımızla uyumu; 13.4 adım 1'de sınanacak.
- Doğrulanamadı: Kullanıcının telefonunun kendi ağımızda VoNR'ı açması; telefon ve operatör profili desteğine bağlıdır (`ims.md`).
- Doğrulanamadı: librohc'nin telefonların ROHC gerçeklemesiyle uyumu; yalnızca kendi kendine çevrim sınandı. Kitaplığın son kararlı sürümü 2019 tarihlidir ([ROHC]).
- Doğrulanamadı: DRX açıkken ses gecikmesinin 80 ms içinde kaldığı; 2.11'deki değerler hesaptır.
- Doğrulanamadı: OAI nrUE'nin ROHC ve GBR akış desteği; [OAI-F] listelemiyor. ROHC, telefon ve Wireshark ile sınanır.
