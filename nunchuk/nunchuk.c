/* SPDX-License-Identifier: GPL-2.0 */
#include <linux/init.h>
#include <linux/module.h>
#include <linux/i2c.h>
#include <linux/of.h>
#include <linux/delay.h>
#include <linux/errno.h>
#include <linux/input.h>

struct nunchuk_dev {
	struct i2c_client *i2c_client;
};

static int nunchuk_probe(struct i2c_client *client)
{

    struct nunchuk_dev *nunchuk;
    struct input_dev *input;
    unsigned char data[6];
    int ret;
    
    nunchuk->i2c_client = client;
    nunchuk = devm_kzalloc(&client->dev,
    				sizeof(*nunchuk),
    				GFP_KERNEL);
    				
    if (!nunchuk)
    	return -ENOMEM;
    	
    input_set_drvdata(input, nunchuk);

    input = devm_input_allocate_device(&client->dev);
    if(!input){
    	dev_err(&client->dev,
                "Failed to allocate input device\n");
    	return -ENOMEM;
    	}
    
    input->name = "Wii Nunchuk";
    input->id.bustype = BUS_I2C;

    /* Declare supported event types */
    set_bit(EV_KEY, input->evbit);

    /* Declare supported buttons */
    set_bit(BTN_C, input->keybit);
    set_bit(BTN_Z, input->keybit);
    
    set_bit(EV_ABS, input->evbit);
    
    input_set_abs_params(input, ABS_X, 0, 255, 4, 4);
    input_set_abs_params(input, ABS_Y, 0, 255, 4, 4);
    
    ret = input_register_device(input);
    if (ret)
    	return ret;
    	
    
    /* First read: discard the data */
    ret = nunchuk_read_registers(client, data);
    if (ret)
        return ret;

    /* Second read: use valid data */
    ret = nunchuk_read_registers(client, data);
    if (ret)
        return ret;

    return 0;
}

static void nunchuk_remove(struct i2c_client *client)
{
}

static void nunchuk_poll(struct input_dev *input){
	struct nunchuk_dev *nunchuk;
	unsigned char data[6];
	int ret;
	int zpressed;
	int cpressed;
	
	nunchuk = input_get_drvdata(input);
	
	ret = nunchuk_read_registers(nunchu->i2c_client, data);
	if (ret)
		return;
		
	zpressed = !(data[5] & 0x01);
    	cpressed = !(data[5] & 0x02);
    	
    	input_report_key(input, BTN_Z, zpressed);
    	input_report_key(input, BTN_C, cpressed);
    	
    	input_report_abs(input, ABS_X, data[0]);
    	input_report_abs(input, ABS_Y, data[1]);
    	
    	input_sync(input);
    	
}
	

static void nunchuk_read_registers(struct i2c_client *client, u8 *data){
	
	int ret;
	u8 cmd = 0x00;
	
	msleep(10);
	
	ret = i2c_master_send(client, *cmd, 1);
	    if (ret < 0) {
        dev_err(&client->dev,
                "Failed to send register read command: %d\n", ret);
        return ret;
    }

    if (ret != 1) {
        dev_err(&client->dev,
                "Incomplete register read command: %d byte(s)\n", ret);
        return -EIO;
    }

	msleep(10);
	
	ret = i2c_master_recv(client, data, 6);
	if (ret < 0) {
		dev_err(&client,->dev, 
			"Failed to read Nunchuk registers: %d\n", ret);
		return ret;
	}
	    if (ret != 6) {
        dev_err(&client->dev,
                "Incomplete register read: %d byte(s)\n", ret);
        return -EIO;
    }
    
    return 0;
    }

static const struct of_device_id nunchuk_of_match[] = {
    { .compatible = "nintendo,nunchuk" },
    { }
};
MODULE_DEVICE_TABLE(of, nunchuk_of_match);

static struct i2c_driver nunchuk_driver = {
    .driver = {
        .name = "nunchuk",
        .of_match_table = nunchuk_of_match,
    },
    .probe = nunchuk_probe,
    .remove = nunchuk_remove,
};

module_i2c_driver(nunchuk_driver);

MODULE_LICENSE("GPL");
