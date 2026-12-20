/* SPDX-License-Identifier: GPL-2.0 */
#ifndef __MT6358_ACCDET_H
#define __MT6358_ACCDET_H

struct device;
struct snd_soc_jack;

#if IS_ENABLED(CONFIG_SND_SOC_MT6358_ACCDET)
int mt6358_accdet_enable_jack_detect(struct device *dev,
				     struct snd_soc_jack *jack);
#else
static inline int mt6358_accdet_enable_jack_detect(struct device *dev,
						   struct snd_soc_jack *jack)
{
	return -EOPNOTSUPP;
}
#endif

#endif
