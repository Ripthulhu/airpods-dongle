#include <stdint.h>
#define BTSDIO_FWBUF_SIZE 4096u
int cybt_awake(void);
typedef enum { CYBT_SUCCESS, CYBT_ERR } cybt_result_t;
typedef struct {
    uint32_t host2bt_in_val, host2bt_out_val, bt2host_in_val, bt2host_out_val;
} cybt_fw_membuf_index_t;
