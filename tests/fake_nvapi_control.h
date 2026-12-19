// SPDX-License-Identifier: GPL-3.0-or-later
/* Independent fake NVAPI runtime for isolated provider tests. No NVIDIA code. */
#ifndef TST_FAKE_NVAPI_CONTROL_H
#define TST_FAKE_NVAPI_CONTROL_H

#ifdef __cplusplus
extern "C" {
#endif

void tst_fake_nvapi_reset();
void tst_fake_nvapi_set_gpu_count(int count);
void tst_fake_nvapi_set_gpu_bus(int index, unsigned int bus);
void tst_fake_nvapi_set_gpu_slot(int index, unsigned int slot);
void tst_fake_nvapi_set_gpu_pci(int index, unsigned int raw_device,
                                unsigned int subsystem, unsigned int revision,
                                unsigned int extended_device);
void tst_fake_nvapi_set_gpu_arch(int index, unsigned int architecture,
                                 unsigned int implementation);
void tst_fake_nvapi_set_initialize_status(int status);
void tst_fake_nvapi_set_enumeration_status(int status);
void tst_fake_nvapi_set_thermal_sensors_status(int status);
void tst_fake_nvapi_set_sensor_bit_limit(int bit_limit);
void tst_fake_nvapi_set_mask_probe_fail_status(int status);
void tst_fake_nvapi_set_raw(int channel, int raw);
void tst_fake_nvapi_set_returned_mask_override(int enabled, unsigned int mask);
void tst_fake_nvapi_set_sensors_fail_count(int count, int status);
void tst_fake_nvapi_invalidate_next_sensor_call();
void tst_fake_nvapi_set_reorder(int enabled);
void tst_fake_nvapi_set_missing_interface(unsigned int id);
unsigned int tst_fake_nvapi_init_calls();
unsigned int tst_fake_nvapi_unload_calls();
unsigned int tst_fake_nvapi_enum_calls();
unsigned int tst_fake_nvapi_sensor_calls();

#ifdef __cplusplus
}
#endif

#endif
