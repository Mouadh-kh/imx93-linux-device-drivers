
// SPDX-License-Identifier: GPL-2.0

#include <linux/init.h>
#include <linux/module.h>
#include <linux/platform_device.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/io.h>
#include <linux/clk.h>
#include <linux/miscdevice.h>
#include <linux/errno.h>
#include <linux/uaccess.h>
#include <linux/interrupt.h>
#include <linux/wait.h>
#include <linux/fs.h>
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/kernel.h>
#include <linux/dmaengine.h>
#include <linux/spinlock.h>
#include <linux/dma-mapping.h>
#include <linux/completion.h>
#include <linux/dmaengine.h>
#include <linux/dma-mapping.h>
#include <linux/iopoll.h>

/* LPUART register offsets and bitfields */

#define LPUART_VERID       0x00

#define LPUART_GLOBAL      0x08
#define LPUART_GLOBAL_RST  BIT(1)

#define LPUART_BAUD        0x10
#define LPUART_BAUD_SBR_MASK 0x1FFF
#define LPUART_BAUD_BOTHEDGE BIT(17)

#define LPUART_STAT        0x14
#define LPUART_STAT_RDRF   BIT(21) /* Receive Data Register Full */
#define LPUART_STAT_TDRE   BIT(23) /* Transmit Data Register Empty */

#define LPUART_CTRL        0x18
#define LPUART_CTRL_TE     BIT(19)
#define LPUART_CTRL_RE     BIT(18)
#define LPUART_CTRL_RIE    BIT(21)

#define LPUART_DATA        0x1C

#define LPUART_FIFO        0x28
#define LPUART_FIFO_TXFE   BIT(7)
#define LPUART_FIFO_RXFE   BIT(3)
#define LPUART_FIFO_TXFLUSH BIT(15)
#define LPUART_FIFO_RXFLUSH BIT(14)

#define GLOBAL_RST_MIN_US 20

#define SERIAL_BUFSIZE 16

/* ioctl commands used by the lab */
#define SERIAL_RESET_COUNTER 0
#define SERIAL_GET_COUNTER   1


#define LPUART_STAT_TC       BIT(22)
#define LPUART_FIFO_TXEMPT   BIT(23)

/*
 * Per-device private data.
 * Each UART device gets its own serial_dev structure.
 */
struct serial_dev {
    void __iomem *regs;
    struct clk *clk;

    struct miscdevice miscdev;

    char rx_buf[SERIAL_BUFSIZE];
    char tx_buf[SERIAL_BUFSIZE];
    
    unsigned int buf_rd;
    unsigned int buf_wr;

    wait_queue_head_t wait;

    unsigned int counter;
    
    spinlock_t lock;
    
    struct resource *res;
    struct device *dev;
    
    /* DMA */
    struct dma_chan *txchan;
    dma_addr_t fifo_dma_addr;
    bool fifo_dma_mapped;
    
    bool txongoing;
    struct completion txcomplete;
};

/* MMIO helpers */

static inline u32 reg_read(struct serial_dev *serial, unsigned int offset)
{
    return readl(serial->regs + offset);
}

static inline void reg_write(struct serial_dev *serial,
                             u32 value,
                             unsigned int offset)
{
    writel(value, serial->regs + offset);
}

/* Baud-rate calculation */

static int lpuart_build_baud_val(unsigned long clk_hz,
                                 unsigned int baud,
                                 u32 *baud_val_out)
{
    unsigned int best_osr = 0;
    unsigned int best_sbr = 0;
    unsigned long best_err = ~0UL;
    unsigned int osr;
    unsigned int sbr;
    unsigned long actual;
    unsigned long err;

    if (!baud_val_out || !baud || !clk_hz)
        return -EINVAL;

    for (osr = 4; osr <= 32; osr++) {
        sbr = DIV_ROUND_CLOSEST(clk_hz, baud * osr);

        if (!sbr || sbr > LPUART_BAUD_SBR_MASK)
            continue;

        actual = clk_hz / (sbr * osr);
        err = abs((long)actual - (long)baud);

        if (err < best_err) {
            best_err = err;
            best_osr = osr;
            best_sbr = sbr;

            if (!err)
                break;
        }
    }

    if (!best_osr || best_err * 100 > baud * 3)
        return -EINVAL;

    *baud_val_out = ((best_osr - 1) << 24) |
                    (best_sbr & LPUART_BAUD_SBR_MASK);

    return 0;
}

/* UART initialization */

static int serial_init_controller(struct serial_dev *serial)
{
    unsigned long clk_freq;
    u32 baud_val;
    int ret;

    clk_freq = clk_get_rate(serial->clk);

    /* Reset controller */
    reg_write(serial, LPUART_GLOBAL_RST, LPUART_GLOBAL);
    fsleep(GLOBAL_RST_MIN_US);
    reg_write(serial, 0, LPUART_GLOBAL);

    /* Disable UART while configuring it */
    reg_write(serial, 0, LPUART_CTRL);
    reg_write(serial, reg_read(serial, LPUART_BAUD) | LPUART_BAUD_TDMAE, LPUART_BAUD);

    /* Flush and enable FIFOs */
    reg_write(serial,
              LPUART_FIFO_TXFLUSH | LPUART_FIFO_RXFLUSH,
              LPUART_FIFO);

    reg_write(serial,
              LPUART_FIFO_TXFE | LPUART_FIFO_RXFE,
              LPUART_FIFO);

    /* Configure baud rate */
    ret = lpuart_build_baud_val(clk_freq, 115200, &baud_val);
    if (ret)
        return ret;

    reg_write(serial,
              baud_val | LPUART_BAUD_BOTHEDGE,
              LPUART_BAUD);

    /* Enable transmitter */
    reg_write(serial, LPUART_CTRL_TE, LPUART_CTRL);

    return 0;
}

/* Send one character through UART */

static void serial_putc(struct serial_dev *serial, char c)
{
    while (!(reg_read(serial, LPUART_STAT) & LPUART_STAT_TDRE))
        cpu_relax();

    reg_write(serial, c, LPUART_DATA);
}

/* UART interrupt handler */

static irqreturn_t serial_interrupt(int irq, void *dev_id)
{
    unsigned long flags;
    struct serial_dev *serial = dev_id;
    unsigned int c;

    /* Check that receive data is actually available */
    if (!(reg_read(serial, LPUART_STAT) & LPUART_STAT_RDRF))
        return IRQ_NONE;

    /* Reading DATA acknowledges the received character */
    c = reg_read(serial, LPUART_DATA);
    
    spin_lock_irqsave(&serial->lock, flags);

    /* Store character in circular buffer */
    serial->rx_buf[serial->buf_wr] = c;

    serial->buf_wr++;

    if (serial->buf_wr == SERIAL_BUFSIZE)
        serial->buf_wr = 0;
        
    spin_unlock_irqrestore(&serial->lock, flags);

    /* Wake up processes waiting for received data */
    wake_up_interruptible(&serial->wait);

    return IRQ_HANDLED;
}

/* Write operation */

static ssize_t serial_write_pio(struct file *file,
                            const char __user *buf,
                            size_t count,
                            loff_t *ppos)
{
    struct miscdevice *miscdev_ptr = file->private_data;
    struct serial_dev *serial;
    char c;
    size_t i;

    serial = container_of(miscdev_ptr, struct serial_dev, miscdev);

    for (i = 0; i < count; i++) {
        if (copy_from_user(&c, &buf[i], 1))
            return i ? i : -EFAULT;

        if (c == '\n') {
            serial_putc(serial, '\r');
            serial->counter++;
        }

        serial_putc(serial, c);
        serial->counter++;
    }

    return count;
}

static void serial_dma_complete(void *arg)
{
    struct serial_dev *serial = arg;

    complete(&serial->txcomplete);
}

static ssize_t serial_write_dma(struct file *file,
                                const char __user *buf,
                                size_t count,
                                loff_t *ppos)
{
    struct miscdevice *miscdev_ptr = file->private_data;
    struct serial_dev *serial;
    struct dma_async_tx_descriptor *desc;
    dma_addr_t dma_addr;
    dma_cookie_t cookie;
    unsigned long flags;
    size_t len;
    size_t done = 0;
    u32 val;
    int ret = 0;

    serial = container_of(miscdev_ptr, struct serial_dev, miscdev);

    if (!count)
        return 0;

    /* Prevent concurrent TX operations */
    spin_lock_irqsave(&serial->lock, flags);

    if (serial->txongoing) {
        spin_unlock_irqrestore(&serial->lock, flags);
        return -EBUSY;
    }

    serial->txongoing = true;

    spin_unlock_irqrestore(&serial->lock, flags);

    /* Single-character writes can use PIO */
    if (count == 1) {
        ret = serial_write_pio(file, buf, count, ppos);
        goto out;
    }

    while (done < count) {

        /* Process at most SERIAL_BUFSIZE bytes */
        len = min_t(size_t, count - done, SERIAL_BUFSIZE);

        /* Copy userspace data into the bounce buffer */
        if (copy_from_user(serial->tx_buf, buf + done, len)) {
            ret = done ? done : -EFAULT;
            goto out;
        }

        /* Map the TX buffer for DMA */
        dma_addr = dma_map_single(serial->dev,
                                  serial->tx_buf,
                                  len,
                                  DMA_TO_DEVICE);

        if (dma_mapping_error(serial->dev, dma_addr)) {
            ret = done ? done : -EIO;
            goto out;
        }

        /* Prepare DMA descriptor */
        reinit_completion(&serial->txcomplete);

        desc = dmaengine_prep_slave_single(serial->txchan,
                                           dma_addr,
                                           len,
                                           DMA_MEM_TO_DEV,
                                           DMA_PREP_INTERRUPT |
                                           DMA_CTRL_ACK);

        if (!desc) {
            dma_unmap_single(serial->dev, dma_addr,
                             len, DMA_TO_DEVICE);

            ret = done ? done : -EIO;
            goto out;
        }

        /* Register completion callback */
        desc->callback = serial_dma_complete;
        desc->callback_param = serial;

        /* Submit DMA transfer */
        cookie = dmaengine_submit(desc);

        ret = dma_submit_error(cookie);

        if (ret) {
            dma_unmap_single(serial->dev, dma_addr,
                             len, DMA_TO_DEVICE);

            if (done)
                ret = done;

            goto out;
        }

        /* Start DMA */
        dma_async_issue_pending(serial->txchan);

        /* Wait until DMA has finished */
        wait_for_completion(&serial->txcomplete);

        /* Release DMA mapping */
        dma_unmap_single(serial->dev, dma_addr,
                         len, DMA_TO_DEVICE);

        /* Wait until UART FIFO is empty */
        ret = readl_poll_timeout(serial->regs + LPUART_FIFO,
                                 val,
                                 val & LPUART_FIFO_TXEMPT,
                                 10,
                                 100000);

        if (ret) {
            if (done)
                ret = done;
            goto out;
        }

        /* Wait until the final character has left the UART */
        ret = readl_poll_timeout(serial->regs + LPUART_STAT,
                                 val,
                                 val & LPUART_STAT_TC,
                                 10,
                                 100000);

        if (ret) {
            if (done)
                ret = done;
            goto out;
        }

        done += len;
        serial->counter += len;
    }

    ret = done;

out:
    /* Release TX ownership */
    spin_lock_irqsave(&serial->lock, flags);

    serial->txongoing = false;

    spin_unlock_irqrestore(&serial->lock, flags);

    return ret;
}

/* Read operation */

static ssize_t serial_read(struct file *file,
                           char __user *buf,
                           size_t count,
                           loff_t *ppos)
{
    struct miscdevice *miscdev_ptr = file->private_data;
    struct serial_dev *serial;
    char c;
    int ret;

    serial = container_of(miscdev_ptr, struct serial_dev, miscdev);

    if (!count)
        return 0;

    /* Sleep until a character is available */
    ret = wait_event_interruptible(serial->wait,
                                   READ_ONCE(serial->buf_wr) !=
                                   READ_ONCE(serial->buf_rd));
    if (ret)
        return ret;

    /* Get one character */
    c = serial->rx_buf[serial->buf_rd];

    spin_lock_irqsave(&serial->lock, flags);
    /* Advance read index */
    serial->buf_rd++;

    if (serial->buf_rd == SERIAL_BUFSIZE)
        serial->buf_rd = 0;
        
    spin_unlock_irqrestore(&serial->lock, flags);

    /* Copy character to userspace */
    if (copy_to_user(buf, &c, 1))
        return -EFAULT;

    return 1;
}

/* ioctl operation */

static long serial_ioctl(struct file *file,
                         unsigned int cmd,
                         unsigned long arg)
{
    struct miscdevice *miscdev_ptr = file->private_data;
    struct serial_dev *serial;

    serial = container_of(miscdev_ptr, struct serial_dev, miscdev);

    switch (cmd) {
    case SERIAL_RESET_COUNTER:
        serial->counter = 0;
        break;

    case SERIAL_GET_COUNTER:
        if (copy_to_user((unsigned int __user *)arg,
                         &serial->counter,
                         sizeof(serial->counter)))
            return -EFAULT;
        break;

    default:
        return -EINVAL;
    }

    return 0;
}

/* File operations */

static const struct file_operations serial_fops_pio = {
    .owner          = THIS_MODULE,
    .read           = serial_read,
    .write          = serial_write_pio,
    .unlocked_ioctl = serial_ioctl,
};

static const struct file_operations serial_fops_dma = {
    .owner          = THIS_MODULE,
    .read           = serial_read,
    .write          = serial_write_dma,
    .unlocked_ioctl = serial_ioctl,
};

/* Device tree matching */

static const struct of_device_id serial_of_match[] = {
    { .compatible = "bootlin,serial" },
    { }
};

MODULE_DEVICE_TABLE(of, serial_of_match);



static int serial_init_dma(struct serial_dev *serial)
{
    struct dma_slave_config txconf = {};
    int ret;

    /* Request the TX DMA channel */
    serial->txchan = dma_request_chan(serial->dev, "tx");

    if (IS_ERR(serial->txchan)) {
        dev_err(serial->dev,
                "Failed to request TX DMA channel: %pe\n",
                serial->txchan);

        ret = PTR_ERR(serial->txchan);
        serial->txchan = NULL;

        return ret;
    }

    /* Map the UART DATA register for DMA */
    serial->fifo_dma_addr =
        dma_map_resource(serial->dev,
                         serial->res->start + LPUART_DATA,
                         4,
                         DMA_TO_DEVICE,
                         0);

    if (dma_mapping_error(serial->dev, serial->fifo_dma_addr)) {
        dev_err(serial->dev, "Failed to map UART FIFO for DMA\n");
        return -EIO;
    }

    serial->fifo_dma_mapped = true;

    /* Configure the DMA transfer */
    txconf.direction = DMA_MEM_TO_DEV;
    txconf.dst_addr = serial->fifo_dma_addr;
    txconf.dst_addr_width = DMA_SLAVE_BUSWIDTH_1_BYTE;
    txconf.dst_maxburst = 1;

    ret = dmaengine_slave_config(serial->txchan, &txconf);
    if (ret) {
        dev_err(serial->dev,
                "Failed to configure TX DMA channel: %d\n", ret);
        return ret;
    }

    return 0;
}

static void serial_cleanup_dma(struct serial_dev *serial)
{
    if (serial->tx_chan) {
        dma_release_channel(serial->tx_chan);
        serial->tx_chan = NULL;
    }
}

/* Probe */

static int serial_probe(struct platform_device *pdev)
{
    
    struct serial_dev *serial;
    int irq;
    int ret;
    char *name;
    u32 verid;
    
    /* Allocate private data */
    serial = devm_kzalloc(&pdev->dev, sizeof(*serial), GFP_KERNEL);
    if (!serial)
        return -ENOMEM;

    spin_lock_init(&serial->lock);
    
    /* Initialize wait queue */
    init_waitqueue_head(&serial->wait);
    
    init_completion(&serial->txcomplete);
    
    serial->dev = &pdev->dev;
    
    platform_set_drvdata(pdev, serial);

    /* Map UART registers */
    serial->regs = devm_platform_ioremap_resource(pdev, 0);
    if (IS_ERR(serial->regs))
        return PTR_ERR(serial->regs);

    /* Get and enable IPG clock */
    serial->clk = devm_clk_get_enabled(&pdev->dev, "ipg");
    if (IS_ERR(serial->clk)) {
        dev_err(&pdev->dev, "Failed to get/enable IPG clock\n");
        return PTR_ERR(serial->clk);
    }

    /* Read UART version */
    verid = reg_read(serial, LPUART_VERID);

    dev_info(&pdev->dev, "LPUART VERID: 0x%08x\n", verid);

    /* Initialize UART controller */
    ret = serial_init_controller(serial);
    if (ret)
        return ret;

    /* Retrieve memory resource for device name */
    serial->res = platform_get_resource(pdev, IORESOURCE_MEM, 0);
    if (!res)
        return -EINVAL;

    name = devm_kasprintf(&pdev->dev, GFP_KERNEL,
                          "serial-%llx",
                          (unsigned long long)res->start);
    if (!name)
        return -ENOMEM;

    /* Retrieve interrupt number */
    irq = platform_get_irq(pdev, 0);
    if (irq < 0)
        return irq;

    /* Register interrupt handler */
    ret = devm_request_irq(&pdev->dev,
                           irq,
                           serial_interrupt,
                           0,
                           dev_name(&pdev->dev),
                           serial);
    if (ret) {
        dev_err(&pdev->dev, "Failed to request IRQ\n");
        return ret;
    }

    /* Register misc character device */
    serial->miscdev.minor = MISC_DYNAMIC_MINOR;
    serial->miscdev.name = name;
    serial->miscdev.fops = &serial_fops;
    serial->miscdev.parent = &pdev->dev;

    /* Initialize DMA */
    ret = serial_init_dma(serial);

    if (ret == -ENODEV) {
         dev_info(serial->dev,
             "No DMA channel available, falling back to PIO\n");

         serial->miscdev.fops = &serial_fops_pio;
    } else if (ret) {
         dev_err(serial->dev, "Failed to initialize DMA: %d\n", ret);
         goto err_dma;
    } else {
         dev_info(serial->dev, "DMA channel initialized\n");

         serial->miscdev.fops = &serial_fops_dma;
    }
    
    ret = misc_register(&serial->miscdev);
    if (ret) {
        dev_err(&pdev->dev, "Failed to register misc device\n");
        return ret;
    }

    dev_info(&pdev->dev, "Registered misc device: %s\n", name);

    /*
     * Enable transmitter, receiver and receive interrupts.
     * Do this after registering the IRQ handler.
     */
    reg_write(serial,
              LPUART_CTRL_TE |
              LPUART_CTRL_RE |
              LPUART_CTRL_RIE,
              LPUART_CTRL);

    return 0;
    
    err_dma:
    	serial_cleanup_dma(serial);
    	return ret;
}

/* Remove */

static void serial_remove(struct platform_device *pdev)
{
    struct serial_dev *serial = platform_get_drvdata(pdev);

    misc_deregister(&serial->miscdev);
    
    serial_cleanup_dma(serial);

    dev_info(&pdev->dev, "Serial device removed\n");
}

/* Platform driver */

static struct platform_driver serial_driver = {
    .driver = {
        .name = "serial",
        .owner = THIS_MODULE,
        .of_match_table = serial_of_match,
    },
    .probe = serial_probe,
    .remove = serial_remove,
};

module_platform_driver(serial_driver);

MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("i.MX93 LPUART serial driver");
