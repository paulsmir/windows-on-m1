/* Speaker link builder; see apple_audio_spk_link.h for the contract and its sources. */
#include "apple_audio_spk_link.h"

static int IsLinkAction(uint8_t kind)
{
    return kind == AA_SA_FSM_PREPARE || kind == AA_SA_FSM_START || kind == AA_SA_FSM_STOP ||
           kind == AA_SA_FSM_UNPREPARE;
}

int AaMachineSpeakerLink(const struct aa_machine *m, uint32_t sample_rate, const struct aa_spk_model *model,
                         struct aa_spk_act a, struct aa_link_config *out)
{
    const struct aa_link_desc *sp;
    struct aa_spk_act now;
    uint32_t i;

    if (!m || !out || !model || !m->soc || !m->speakers.present || !model->enabled)
        return -1;
    now = AaSpkNext(model);
    if (!IsLinkAction(a.kind) || now.kind != a.kind) /* the model's current decision is the only key */
        return -1;
    if (sample_rate != AA_SPK_RATE || (m->protection && m->protection->sample_rate != sample_rate))
        return -1;
    sp = &m->speakers;
    if (sp->fe_cluster >= m->soc->mca_nclusters || sp->be_port_mask == 0 ||
        (sp->be_port_mask & m->headphone.be_port_mask) != 0)
        return -1;
    for (i = 0; i < sizeof(*out); i++)
        ((unsigned char *)out)[i] = 0;
    out->fe_cluster = sp->fe_cluster;
    for (i = 8u; i-- > 0;) {
        if (sp->be_port_mask & (1u << i))
            out->be_port = (uint8_t)i; /* lowest port */
    }
    out->be_port_mask = sp->be_port_mask;
    out->channels = AA_SPK_CHANNELS;
    out->slots = sp->slots;
    out->slot_width = sp->slot_width;
    out->sample_width = AA_SPK_CONTAINER_BYTES * 8u;
    out->bclk_ratio = sp->bclk_ratio;
    out->sample_rate = sample_rate;
    out->slot_mask = sp->slots >= 32u ? 0xffffffffu : ((1u << sp->slots) - 1u); /* macaudio_fe_init */
    out->nco_fin_hz = m->soc->nco_ref_hz;
    out->nco_channel = m->soc->nco_for_cluster[sp->fe_cluster];
    out->nclusters = m->soc->mca_nclusters;
    out->forbidden_port_mask = m->headphone.present ? m->headphone.be_port_mask : 0;
    out->max_bclk_hz = sp->max_bclk_hz;
    out->write_full = 1; /* EXP2770 candidate a: no kept bits in cluster 1, its ports, the adapter */
    return AaMcaLinkValid(out) ? 0 : -1;
}

int AaMachineSpeakerAdmacChannel(const struct aa_machine *m, uint32_t *ch)
{
    uint32_t c;

    if (!m || !ch || !m->soc || !m->speakers.present)
        return -1;
    c = m->speakers.admac_tx_channel;
    if ((c & 1u) || c >= m->soc->admac_nchannels)
        return -1; /* even channels are TX (apple-admac.c admac_chan_direction) */
    if (m->headphone.present && (c == m->headphone.admac_tx_channel || c == m->headphone.admac_rx_channel))
        return -1; /* collides with a headphone direction (today's generated table: 0) */
    *ch = c;
    return 0;
}
