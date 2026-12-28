#include <linux/list.h>
#include <linux/sizes.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/sched.h>
#include <linux/module.h>
#include <linux/mutex.h>
#include <linux/uaccess.h>
#include <linux/version.h>

#if (LINUX_VERSION_CODE >= KERNEL_VERSION(4, 14, 0))
#include <linux/vmalloc.h>
#endif

#include "teek_client_constants.h"
#include "mailbox_mempool.h"
#include "tc_ns_log.h"
#include "smc.h"
#include "kk-securec.h"

#define MAILBOX_PAGE_MAX (MAILBOX_POOL_SIZE >> PAGE_SHIFT)
static int getmax_order;

struct mb_page_t {
	struct list_head node;
	struct page *page;
	int order; //block size
	unsigned int count; //whether be used
};

struct mb_free_area_t {
	struct list_head page_list;
	int order;
};

struct mb_zone_t {
	struct page *all_pages;
	struct mb_page_t pages[MAILBOX_PAGE_MAX];
	struct mb_free_area_t free_areas[0];
};

static struct mb_zone_t *m_zone;
static struct mutex mb_lock;

void *mailbox_alloc(size_t size, int flag)
{
	unsigned int i;
	struct mb_page_t *pos = (struct mb_page_t *)NULL;
	struct list_head *head = NULL;
	unsigned int order = get_order(ALIGN(size, SZ_4K));

	if (!size || !m_zone) {
		tlogw("alloc 0 size mailbox or zone struct is NULL\n");
		return NULL;
	}

	if (order > getmax_order || order < 0) {
		tloge("invalid order %d\n", order);
		return NULL;
	}

	mutex_lock(&mb_lock);
	for (i = order; i <= (unsigned int)getmax_order; i++) {
		unsigned int j;

		head = &m_zone->free_areas[i].page_list;
		if (list_empty(head))
			continue;

		pos = list_first_entry(head, struct mb_page_t, node);

		pos->count = 1;
		pos->order = order;

		/* split and add free list */
		for (j = order; j < i; j++) {
			struct mb_page_t *new_page = NULL;

			new_page = pos + (1<<j);
			new_page->count = 0;
			new_page->order = j;
			list_add_tail(&new_page->node, &m_zone->free_areas[j].page_list);
		}
		list_del(&pos->node);
		mutex_unlock(&mb_lock);

		if (flag & MB_FLAG_ZERO) {
			if (memset_s(page_address(pos->page), ALIGN(size, SZ_4K),
					0, ALIGN(size, SZ_4K)))
				tloge("clean mailbox failed\n");
		}
		return page_address(pos->page);
	}
	mutex_unlock(&mb_lock);

	return NULL;
}

static void add_max_order_block(unsigned int idex)
{
	struct mb_page_t *self = NULL;

	if (idex != getmax_order || !m_zone)
		return;

	/*
	 * when idex equal max order, no one use mailbox mem,
	 * we need to hang all pages in the last free area page list
	 */
	self = &m_zone->pages[0];
	list_add_tail(&self->node,
		&m_zone->free_areas[getmax_order].page_list);
}

void mailbox_free(const void *ptr)
{
	unsigned int i;
	struct page *page = NULL;
	struct mb_page_t *self = NULL;
	struct mb_page_t *buddy = NULL;
	unsigned int self_idx, buddy_idx;

	if (!ptr || !m_zone) {
		tloge("invalid ptr\n");
		return;
	}

	page = virt_to_page(ptr);
	if (page < m_zone->all_pages || page >= (m_zone->all_pages + MAILBOX_PAGE_MAX)) {
		tloge("invalid ptr to free in mailbox\n");
		return;
	}

	mutex_lock(&mb_lock);
	self_idx = page - m_zone->all_pages;
	self = &m_zone->pages[self_idx];
	if (!self->count) {
		tloge("already freed in mailbox\n");
		mutex_unlock(&mb_lock);
		return;
	}

	for (i = (unsigned int)self->order; i <= (unsigned int)getmax_order; i++) {
		self_idx = page - m_zone->all_pages;
		buddy_idx = self_idx ^ (1 << i);

		self = &m_zone->pages[self_idx];
		buddy = &m_zone->pages[buddy_idx];

		self->count = 0;

		/* is buddy free ? */
		if (buddy->order == i && buddy->count == 0) {
			/* release buddy */
			list_del(&buddy->node);

			/* combine self and buddy */
			if (self_idx > buddy_idx) {
				page = buddy->page;
				buddy->order = i+1;
				self->order = -1;
			} else {
				self->order = i+1;
				buddy->order = -1;
			}
		} else {
			/* release self */
			list_add_tail(&self->node, &m_zone->free_areas[i].page_list);
			mutex_unlock(&mb_lock);
			return;
		}
	}
	add_max_order_block(i);
	mutex_unlock(&mb_lock);
}

struct mb_cmd_pack *mailbox_alloc_cmd_pack(void)
{
	void *pack = mailbox_alloc(SZ_4K, MB_FLAG_ZERO);

	if (NULL == pack)
		tloge("alloc mb cmd pack failed\n");

	return (struct mb_cmd_pack *)pack;
}

void *mailbox_copy_alloc(const void *src, size_t size)
{
	void *mb_ptr = NULL;

	if ((NULL == src) || (0 == size)) {
		tloge("invali src to alloc mailbox copy\n");
		return NULL;
	}

	mb_ptr = mailbox_alloc(size, 0);
	if (NULL == mb_ptr) {
		tloge("alloc size(%zu) mailbox failed\n", size);
		return NULL;
	}

	if (memcpy_s(mb_ptr, size, src, size)) {
		tloge("memcpy to mailbox failed\n");
		mailbox_free(mb_ptr);
		return NULL;
	}

	return mb_ptr;
}

static int mailbox_register(const void *mb_pool, unsigned int size)
{
	char *uuid;
	TC_NS_Operation *operation;
	TC_NS_SMC_CMD *smc_cmd;
	int ret = 0;

	smc_cmd = kzalloc(sizeof(TC_NS_SMC_CMD), GFP_KERNEL);
	if (smc_cmd == NULL)
	{
		return -EIO;
	}

	uuid = kzalloc(sizeof(char)*17, GFP_KERNEL);
	if (uuid == NULL)
	{
		ret = -EIO;
		goto free_smc_cmd;
	}

	operation = kzalloc(sizeof(TC_NS_Operation), GFP_KERNEL);
	if (operation == NULL)
	{
		ret = -EIO;
		goto free_uuid;
	}

	operation->paramTypes = TEE_PARAM_TYPE_VALUE_INPUT | (TEE_PARAM_TYPE_VALUE_INPUT << 4);
	operation->params[0].value.a = virt_to_phys(mb_pool);
	operation->params[0].value.b = virt_to_phys(mb_pool) >> 32;
	operation->params[1].value.a = size;

	uuid[0] = 1;
	smc_cmd->uuid_phys = virt_to_phys(uuid);
	smc_cmd->uuid_h_phys = virt_to_phys(uuid) >> 32;
	smc_cmd->cmd_id = GLOBAL_CMD_ID_REGISTER_MAILBOX;
	smc_cmd->operation_phys = virt_to_phys(operation);
	smc_cmd->operation_h_phys = virt_to_phys(operation) >> 32;

	ret = TC_NS_SMC(smc_cmd, 0);
	if (TEEC_SUCCESS != ret) {
		tloge("resigter mailbox failed\n");
		ret = -EIO;
		goto free_operation;
    }

free_operation:
	kfree(operation);
	operation = NULL;
free_uuid:
	kfree(uuid);
	uuid = NULL;
free_smc_cmd:
	kfree(smc_cmd);
	smc_cmd = NULL;
	return ret;

}

int mailbox_mempool_init(void)
{
	int i;
	struct mb_page_t *mb_page = NULL;
	struct mb_free_area_t *area = NULL;
	struct page *all_pages = NULL;
	size_t zone_len;
	
	getmax_order = get_order(MAILBOX_POOL_SIZE);
	tloge("in this RE, mailbox max order is: %d\n", getmax_order);
	
	zone_len = sizeof(*area) * (getmax_order + 1) + sizeof(*m_zone);
	m_zone = kzalloc(zone_len, GFP_KERNEL);
	if (ZERO_OR_NULL_PTR((unsigned long)(uintptr_t)m_zone)) {
		tloge("fail to alloc zone struct\n");
		return -ENOMEM;
	}

	/* zeroed: the pool is later shared with the secure world */
	all_pages = alloc_pages(GFP_KERNEL | __GFP_ZERO, getmax_order);
	if (!all_pages) {
		tloge("fail to alloc mailbox mempool\n");
		kfree(m_zone);
		m_zone = NULL;
		return -ENOMEM;
	}

	for (i = 0; i < MAILBOX_PAGE_MAX; i++) {
		m_zone->pages[i].order = -1;
		m_zone->pages[i].count = 0;
		m_zone->pages[i].page = &all_pages[i];
	}
	m_zone->pages[0].order = getmax_order;

	for (i = 0; i <= getmax_order; i++) {
		area = &m_zone->free_areas[i];
		INIT_LIST_HEAD(&area->page_list);
		area->order = i;
	}

	mb_page = &m_zone->pages[0];
	list_add_tail(&mb_page->node, &area->page_list);

	m_zone->all_pages = all_pages;

	mutex_init(&mb_lock);

	return 0;
}

/*
 * Stage 4: tell the TEE where the pool is (GLOBAL_CMD_ID_REGISTER_MAILBOX,
 * physical address + size). Until this succeeds nothing may be allocated
 * from the pool for a command.
 */
int tc_stage_mailbox(void)
{
	int ret;

	if (!m_zone || !m_zone->all_pages)
		return -ENODEV;
	ret = mailbox_register(page_address(m_zone->all_pages),
			       MAILBOX_POOL_SIZE);
	if (ret)
		tloge("register mailbox failed\n");
	return ret;
}

void mailbox_mempool_destroy(void)
{
	__free_pages(m_zone->all_pages, getmax_order);
	m_zone->all_pages = NULL;
	kfree(m_zone);
	m_zone = NULL;
}
