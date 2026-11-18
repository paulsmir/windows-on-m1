/*
 * Machine lookup and part-backend selection (no machine data here: the
 * tables are in apple_audio_machines.generated.c).
 */
#include "apple_audio_machine.h"
#include "apple_audio_codecs.h"

static int StrEqN(const char *a, const char *b, size_t len)
{
    size_t i;

    if (!a || !b)
        return 0;
    for (i = 0; i < len; i++) {
        if (a[i] != b[i] || a[i] == '\0')
            return 0;
    }
    return a[len] == '\0';
}

const struct aa_machine *AaMachineFind(const char *machine_id, size_t len)
{
    uint32_t i;

    if (!machine_id || len == 0 || len > 32)
        return NULL;
    for (i = 0; i < g_aa_machine_count; i++) {
        if (StrEqN(g_aa_machines[i]->machine_id, machine_id, len))
            return g_aa_machines[i];
    }
    return NULL;
}

int AaMachineMemAccept(const struct aa_machine *m, uint32_t index, uint64_t base, uint64_t length)
{
    if (!m || index >= AA_MMIO_MAX || m->mmio[index].size == 0)
        return 0; /* beyond the roles, or an optional role this machine does not have */
    return m->mmio[index].base == base && m->mmio[index].size == length;
}

int AaMachineMemCountOk(const struct aa_machine *m, uint32_t count)
{
    if (!m)
        return 0;
    return count == AA_MMIO_COUNT || (count == AA_MMIO_MAX && m->mmio[AA_MMIO_AMP_I2C].size != 0);
}

int AaMachineHeadphoneLink(const struct aa_machine *m, uint32_t sample_rate,
                           struct aa_link_config *out)
{
    const struct aa_link_desc *hp;
    uint32_t i;

    if (!m || !out || !m->soc || !m->headphone.present)
        return -1;
    hp = &m->headphone;
    if (hp->fe_cluster >= m->soc->mca_nclusters || hp->be_port_mask == 0 ||
        (hp->be_port_mask & (hp->be_port_mask - 1u)) != 0)
        return -1; /* headphone link drives exactly one port */
    for (i = 0; i < sizeof(*out); i++)
        ((unsigned char *)out)[i] = 0;
    out->fe_cluster = hp->fe_cluster;
    for (i = 0; i < 8u; i++) {
        if (hp->be_port_mask & (1u << i))
            out->be_port = (uint8_t)i;
    }
    out->channels = AA_HP_CHANNELS;
    out->slots = hp->slots;
    out->slot_width = hp->slot_width;
    out->sample_width = AA_HP_CONTAINER_BYTES * 8u; /* Windows 24-in-32 / 32-bit containers are MSB aligned */
    out->bclk_ratio = hp->bclk_ratio;
    out->sample_rate = sample_rate;
    out->slot_mask = (1u << hp->slots) - 1u;
    out->nco_fin_hz = m->soc->nco_ref_hz;
    out->nco_channel = m->soc->nco_for_cluster[hp->fe_cluster];
    out->nclusters = m->soc->mca_nclusters;
    out->forbidden_port_mask = m->speakers.present ? m->speakers.be_port_mask : 0;
    out->max_bclk_hz = hp->max_bclk_hz;
    if (out->forbidden_port_mask & hp->be_port_mask)
        return -1; /* table error: headphone shares a speaker port */
    return AaMcaLinkValid(out) ? 0 : -1;
}

int32_t AaHpTargetDb(int32_t user_cdb, int32_t ceiling_db)
{
    int32_t db = user_cdb >= 0 ? 0 : -((-user_cdb + 99) / 100);

    if (ceiling_db > 0)
        ceiling_db = 0;
    return db > ceiling_db ? ceiling_db : db;
}

/* ------------------------------------------------------------- backends -- */

static uint32_t Cs42l83Id(uint8_t a, uint8_t b, uint8_t c)
{
    return Cs42l83DeviceId(a, b, c);
}

static int Cs42l83Jack(uint8_t status)
{
    enum cs42l83_jack j = Cs42l83JackDecode(status);
    return j == CS42L83_JACK_PLUGGED ? 1 : (j == CS42L83_JACK_UNPLUGGED ? 0 : -1);
}

static int Cs42l83HsMic(uint8_t status)
{
    return Cs42l83HsTypeHasMic(Cs42l83HsTypeDecode(status));
}

static const struct aa_hp_codec_ops g_cs42l83_ops = {
    CS42L83_CHIP_ID,
    1u,
    CS42L83_REG_PAGE,
    {CS42L83_DEVID_AB, CS42L83_DEVID_CD, CS42L83_DEVID_E},
    {CS42L83_MIXER_CHA_VOL, CS42L83_MIXER_CHB_VOL},
    CS42L83_TSRS_PLUG_STATUS,
    CS42L83_TS_PLUG,
    Cs42l83Id,
    Cs42l83PlanInit,
    Cs42l83PlanPlaybackConfigure,
    Cs42l83PlanPlaybackUnmuteForClock,
    Cs42l83PlanPlaybackMute,
    Cs42l83MixerVolumeReg,
    Cs42l83PlanJackDetectInit,
    Cs42l83Jack,
    CS42L83_HS_DET_STATUS,
    Cs42l83PlanHsTypeDetectStart,
    Cs42l83PlanHsTypeDetectFinish,
    Cs42l83PlanHsBiasOff,
    Cs42l83HsMic,
    Cs42l83PlanHpMute,
    Cs42l83PlanCaptureFormat,
    Cs42l83PlanCapturePowerUp,
    Cs42l83PlanCapturePowerDown,
    Cs42l83PlanMixerRamp,
};

static const struct aa_amp_ops g_tas2770_ops = {
    TAS2770_DVC_LOCK_FLOOR,
    Tas2770DvcRegForCentiDb,
    Tas2770AmpGainReg,
};

const struct aa_hp_codec_ops *AaHpCodecOps(enum aa_codec_kind kind)
{
    return kind == AA_CODEC_CS42L83 ? &g_cs42l83_ops : NULL;
}

const struct aa_amp_ops *AaAmpOps(enum aa_amp_kind kind)
{
    return kind == AA_AMP_TAS2770 ? &g_tas2770_ops : NULL;
}
