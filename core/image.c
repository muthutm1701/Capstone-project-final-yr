#include "image.h"
#include "port.h"

const image_header_t *image_header(uint8_t slot)
{
    return (const image_header_t *)port_flash_ptr(slot_base(slot));
}

int image_check_header(const image_header_t *hdr, uint8_t slot)
{
    if (!slot_valid(slot))
        return SB_ERR_ARG;
    if (hdr->magic != IMAGE_MAGIC)
        return SB_ERR_MAGIC;
    if (hdr->header_version != IMAGE_HEADER_VERSION)
        return SB_ERR_HDR_VERSION;
    /* The app is not position-independent: it only works at the address it
     * was linked for, so an image built for the other slot is refused. */
    if (hdr->load_addr != slot_base(slot) + IMAGE_HEADER_AREA)
        return SB_ERR_LOAD_ADDR;
    if (hdr->body_size < IMAGE_MIN_BODY || hdr->body_size > IMAGE_MAX_BODY)
        return SB_ERR_SIZE;
    return SB_OK;
}
