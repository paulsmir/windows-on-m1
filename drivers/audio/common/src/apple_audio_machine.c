/*
 * Machine lookup and part-backend selection (no machine data here: the
 * tables are in apple_audio_machines.generated.c).
 */
#include "apple_audio_machine.h"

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

int AaMachineMemAccept(const struct aa_machine *m, uint32_t seen_mask, uint64_t base, uint64_t length)
{
    uint32_t role;

    if (!m || length == 0)
        return -1;
    for (role = 0; role < AA_MMIO_MAX; role++) {
        /* size 0 = an optional role this machine does not have: never matches */
        if (m->mmio[role].size != 0 && m->mmio[role].base == base && m->mmio[role].size == length)
            return (seen_mask & (1u << role)) ? -1 : (int)role;
    }
    return -1;
}

int AaMachineMemSetOk(const struct aa_machine *m, uint32_t seen_mask)
{
    const uint32_t required = (1u << AA_MMIO_COUNT) - 1u;
    uint32_t role;

    if (!m || (seen_mask & required) != required || (seen_mask >> AA_MMIO_MAX) != 0)
        return 0;
    for (role = AA_MMIO_COUNT; role < AA_MMIO_MAX; role++) {
        if ((seen_mask & (1u << role)) && m->mmio[role].size == 0)
            return 0;
    }
    return 1;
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
    out->be_port_mask = hp->be_port_mask;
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

uint32_t AaMachineI2cHz(const struct aa_machine *m, uint32_t role)
{
    uint32_t i;

    if (!m)
        return 0;
    if (role == AA_MMIO_CODEC_I2C)
        return m->hp_codec.i2c_bus_hz;
    for (i = 0; i < m->amps.count && i < AA_MAX_AMPS; i++)
        if (m->amps.link[i].i2c_role == role)
            return m->amps.link[i].i2c_bus_hz;
    return 0;
}

/* The part backends (AaHpCodecOps / AaAmpOps) live in apple_audio_codecs.c. */
