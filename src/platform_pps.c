#include "platform_pps.h"
#include "platform_file.h"

#include <string.h>
#include <sys/pps.h>

int pps_check_attribute_contains(const char *pps_path, const char *attr_name, const char *expected_val)
{
    char buf[2048];
    if (read_file(pps_path, buf, sizeof(buf)) < 0)
        return 0;

    char *ptr = buf;
    pps_attrib_t info;
    const char *attrs[] = {attr_name, NULL};

    while (ppsparse(&ptr, NULL, attrs, &info, 0) > PPS_END)
    {
        if (info.attr_name && strcmp(info.attr_name, attr_name) == 0)
        {
            if (info.value && strstr(info.value, expected_val) != NULL)
            {
                return 1;
            }
        }
    }
    return 0;
}
